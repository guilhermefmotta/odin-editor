/*
 * native-hello: a native-executable Odin plugin in plain C (docs/plans/plugins.md B2, G3).
 *
 * Odin starts this program (the manifest's `native` entry for the platform) with stdin / stdout
 * pipes and speaks line-delimited JSON-RPC 2.0 with it, the same protocol as odin-plugin-host:
 *
 *   editor -> plugin   plugin.load, plugin.unload, command.invoke (requests), event (notifications)
 *   plugin -> editor   commands.register, workspace.read / write, ui.toast, log.write (requests)
 *
 * Build:  cc -O2 -o bin/<platform>/native-hello src/main.c       (platform: macos-arm64, linux-x86_64...)
 *         cl /O2 /Fe:bin\windows-x86_64\native-hello.exe src\main.c
 *
 * The JSON handling is deliberately tiny (a sample, no library): it reads the top-level members
 * the editor writes first ("id", "method") and the few parameters it needs. A real plugin would
 * use a JSON library.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#define getpid _getpid
static void sleep_ms(int ms) { Sleep(ms); }
#else
#include <unistd.h>
static void sleep_ms(int ms) { usleep(ms * 1000); }
#endif

#if defined(__APPLE__)
#define PLATFORM_OS "macos"
#elif defined(_WIN32)
#define PLATFORM_OS "windows"
#else
#define PLATFORM_OS "linux"
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#define PLATFORM_ARCH "arm64"
#else
#define PLATFORM_ARCH "x86_64"
#endif

static char g_plugin_id[256] = "odin.native-hello";
static long g_next_id = 1000;

/* ---- lines ---- */

/* one line of stdin, without its newline; NULL at the end (the caller frees it) */
static char* read_line(void) {
	size_t size = 4096, length = 0;
	char* line = (char*)malloc(size);
	int c;
	if (!line) return NULL;
	while ((c = fgetc(stdin)) != EOF && c != '\n') {
		if (length + 2 > size) {
			char* bigger = (char*)realloc(line, size * 2);
			if (!bigger) {
				free(line);
				return NULL;
			}
			line = bigger;
			size *= 2;
		}
		line[length++] = (char)c;
	}
	if (c == EOF && length == 0) {
		free(line);
		return NULL;
	}
	if (length > 0 && line[length - 1] == '\r') length--;
	line[length] = '\0';
	return line;
}

static void send_line(const char* text) {
	fputs(text, stdout);
	fputc('\n', stdout);
	fflush(stdout);
}

/* ---- tiny JSON ---- */

/* the value after "key": (the first one in the text), NULL when absent */
static const char* find_value(const char* json, const char* key) {
	char pattern[128];
	const char* at;
	snprintf(pattern, sizeof(pattern), "\"%s\"", key);
	at = strstr(json, pattern);
	if (!at) return NULL;
	at += strlen(pattern);
	while (*at == ' ' || *at == '\t') at++;
	if (*at != ':') return NULL;
	at++;
	while (*at == ' ' || *at == '\t') at++;
	return at;
}

/* a JSON string at `at` decoded into out (UTF-8); returns its length, -1 when it is not a string */
static long decode_string(const char* at, char* out, size_t out_size) {
	long length = 0;
	if (!at || *at != '"') return -1;
	at++;
	while (*at && *at != '"') {
		char c = *at++;
		if (c == '\\') {
			char e = *at++;
			unsigned cp = 0;
			switch (e) {
			case 'n': c = '\n'; break;
			case 't': c = '\t'; break;
			case 'r': c = '\r'; break;
			case 'b': c = '\b'; break;
			case 'f': c = '\f'; break;
			case 'u': {
				int i;
				for (i = 0; i < 4 && at[i]; i++) {
					char h = at[i];
					cp = cp * 16 + (unsigned)(h >= 'a' ? h - 'a' + 10 : h >= 'A' ? h - 'A' + 10 : h - '0');
				}
				at += 4;
				/* the UTF-8 bytes of a BMP code point (surrogates counted as 3 each: a sample) */
				if (cp < 0x80) c = (char)cp;
				else {
					int n = cp < 0x800 ? 2 : 3;
					if (out && (size_t)(length + n) < out_size) {
						if (n == 2) {
							out[length] = (char)(0xC0 | (cp >> 6));
							out[length + 1] = (char)(0x80 | (cp & 0x3F));
						} else {
							out[length] = (char)(0xE0 | (cp >> 12));
							out[length + 1] = (char)(0x80 | ((cp >> 6) & 0x3F));
							out[length + 2] = (char)(0x80 | (cp & 0x3F));
						}
					}
					length += n;
					continue;
				}
				break;
			}
			default: c = e; break; /* \" \\ \/ */
			}
		}
		if (out && (size_t)length + 1 < out_size) out[length] = c;
		length++;
	}
	if (out && out_size) out[(size_t)length < out_size ? (size_t)length : out_size - 1] = '\0';
	return length;
}

/* the raw id token ("7"), into out */
static int read_id(const char* json, char* out, size_t out_size) {
	const char* at = find_value(json, "id");
	size_t n = 0;
	if (!at) return 0;
	while (at[n] && at[n] != ',' && at[n] != '}' && n + 1 < out_size) {
		out[n] = at[n];
		n++;
	}
	out[n] = '\0';
	return n > 0 && strcmp(out, "null") != 0;
}

/* text with the escapes JSON needs */
static void quote(const char* text, char* out, size_t out_size) {
	size_t n = 0;
	if (n + 1 < out_size) out[n++] = '"';
	for (; *text && n + 7 < out_size; text++) {
		unsigned char c = (unsigned char)*text;
		if (c == '"' || c == '\\') {
			out[n++] = '\\';
			out[n++] = (char)c;
		} else if (c == '\n') {
			out[n++] = '\\';
			out[n++] = 'n';
		} else if (c < 0x20) {
			n += (size_t)snprintf(out + n, out_size - n, "\\u%04x", c);
		} else {
			out[n++] = (char)c;
		}
	}
	if (n + 1 < out_size) out[n++] = '"';
	out[n] = '\0';
}

/* ---- messages ---- */

static void respond(const char* id, const char* result_json) {
	char line[8192];
	snprintf(line, sizeof(line), "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}", id, result_json);
	send_line(line);
}

static void respond_error(const char* id, int code, const char* message) {
	char line[4096], q[2048];
	quote(message, q, sizeof(q));
	snprintf(line, sizeof(line), "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%d,\"message\":%s}}", id, code, q);
	send_line(line);
}

/* a request to the editor; returns its id */
static long request(const char* method, const char* params_json) {
	char line[8192];
	long id = g_next_id++;
	snprintf(line, sizeof(line), "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"%s\",\"params\":%s}", id, method, params_json);
	send_line(line);
	return id;
}

/* requests and events that came while a command waited for the editor: handled after it, in order */
struct queued {
	char* line;
	struct queued* next;
};
static struct queued* g_first = NULL;
static struct queued** g_last = &g_first;

static void queue_line(char* line) {
	struct queued* q = (struct queued*)malloc(sizeof(*q));
	if (!q) {
		free(line);
		return;
	}
	q->line = line;
	q->next = NULL;
	*g_last = q;
	g_last = &q->next;
}

/* the oldest queued line, else one from stdin */
static char* next_line(void) {
	struct queued* q = g_first;
	char* line;
	if (!q) return read_line();
	line = q->line;
	g_first = q->next;
	if (!g_first) g_last = &g_first;
	free(q);
	return line;
}

/* waits for the response to request `id` (requests that come meanwhile are queued); NULL when stdin ended */
static char* wait_response(long id) {
	char want[32];
	snprintf(want, sizeof(want), "%ld", id);
	for (;;) {
		char got[64];
		char* line = read_line();
		if (!line) return NULL;
		if (!find_value(line, "method") && read_id(line, got, sizeof(got)) && strcmp(got, want) == 0) return line;
		if (find_value(line, "method")) queue_line(line); /* a request or event meanwhile */
		else free(line);
	}
}

static void register_commands(void) {
	static const char* commands[][2] = {
		{ "greet", "Native Hello: Greet" },
		{ "count", "Native Hello: Count README.md Bytes" },
		{ "write", "Native Hello: Write a File" },
		{ "crash", "Native Hello: Crash (test)" },
		{ "hang", "Native Hello: Hang (test)" },
	};
	size_t i;
	for (i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
		char params[512], title[256];
		quote(commands[i][1], title, sizeof(title));
		snprintf(params, sizeof(params), "{\"command\":\"%s.%s\",\"title\":%s}", g_plugin_id, commands[i][0], title);
		request("commands.register", params); /* the responses are read (and ignored) by the main loop */
	}
	request("log.write", "{\"level\":\"info\",\"message\":\"native-hello loaded\"}");
}

static void invoke(const char* id, const char* line) {
	char command[256] = "";
	const char* params = find_value(line, "params");
	const char* dot;
	decode_string(params ? find_value(params, "command") : NULL, command, sizeof(command));
	dot = strrchr(command, '.');
	dot = dot ? dot + 1 : command;
	if (strcmp(dot, "greet") == 0) {
		char result[512];
		snprintf(result, sizeof(result), "{\"message\":\"Hello from native code (C, %s-%s, pid %d)\"}", PLATFORM_OS, PLATFORM_ARCH, (int)getpid());
		request("ui.toast", "{\"text\":\"Hello from native code\"}");
		respond(id, result);
	} else if (strcmp(dot, "count") == 0) {
		/* the editor reads the file through the workspace's Host: a remote workspace's file on the remote */
		long rid = request("workspace.read", "{\"path\":\"README.md\"}");
		char* reply = wait_response(rid);
		char result[256];
		const char* text;
		if (!reply) exit(0);
		text = find_value(reply, "error") ? NULL : find_value(reply, "result"); /* the file's text */
		if (!text) {
			char message[1024] = "workspace.read failed";
			const char* m = find_value(reply, "message");
			if (m) decode_string(m, message, sizeof(message));
			respond_error(id, -32603, message);
		} else {
			snprintf(result, sizeof(result), "{\"bytes\":%ld}", decode_string(text, NULL, 0));
			respond(id, result);
		}
		free(reply);
	} else if (strcmp(dot, "write") == 0) {
		long rid = request("workspace.write", "{\"path\":\"native-hello.txt\",\"text\":\"written by native code\\n\"}");
		char* reply = wait_response(rid);
		if (!reply) exit(0);
		if (find_value(reply, "error")) respond_error(id, -32603, "workspace.write failed");
		else respond(id, "{\"written\":\"native-hello.txt\"}");
		free(reply);
	} else if (strcmp(dot, "crash") == 0) {
		fprintf(stderr, "native-hello: crashing on purpose\n");
		fflush(stderr);
		exit(3);
	} else if (strcmp(dot, "hang") == 0) {
		for (;;) sleep_ms(1000); /* never answers: the editor's time budget stops it */
	} else {
		respond_error(id, -32602, "unknown command");
	}
}

static void handle(char* line) {
	char id[64] = "", method[128] = "";
	const int has_id = read_id(line, id, sizeof(id));
	if (decode_string(find_value(line, "method"), method, sizeof(method)) < 0) return; /* a response: nothing waits for it */
	if (strcmp(method, "plugin.load") == 0) {
		const char* params = find_value(line, "params");
		if (params) decode_string(find_value(params, "id"), g_plugin_id, sizeof(g_plugin_id));
		if (has_id) respond(id, "{}");
		register_commands();
	} else if (strcmp(method, "plugin.unload") == 0) {
		if (has_id) respond(id, "{}");
		exit(0);
	} else if (strcmp(method, "command.invoke") == 0) {
		if (has_id) invoke(id, line);
	} else if (strcmp(method, "event") == 0) {
		fprintf(stderr, "native-hello: event %s\n", line);
		fflush(stderr);
	} else if (has_id) {
		respond_error(id, -32601, "method not found");
	}
}

int main(void) {
	char* line;
#ifdef _WIN32
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
#endif
	while ((line = next_line()) != NULL) {
		handle(line);
		free(line);
	}
	return 0;
}
