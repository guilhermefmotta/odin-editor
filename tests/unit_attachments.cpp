// Files attached to a message (src/session/attachments, src/session/doc_extract): the text of
// documents (csv / tsv / text, docx / xlsx / pptx from their zip XML), the attachments' list after
// the text and its way back from a transcript, and what each engine gets: Claude Code's stream-json
// user message, an ACP agent's session/prompt blocks (with and without embeddedContext).
#include "engine/acp_protocol.hpp"
#include "session/agent_protocol.hpp"
#include "session/attachments.hpp"
#include "session/doc_extract.hpp"

#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                  \
	do {                                                                                  \
		++g_checks;                                                                       \
		if (!(condition)) {                                                               \
			++g_failures;                                                                 \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                 \
	} while (0)

using namespace ed;
using namespace ed::session;
using engine::acp::Client;
using engine::acp::Out;

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// ---- a zip writer (stored, or deflated with zlib) for the fixtures ----

void put16(std::string& s, uint32_t v) {
	s += static_cast<char>(v & 0xFF);
	s += static_cast<char>((v >> 8) & 0xFF);
}
void put32(std::string& s, uint32_t v) {
	put16(s, v & 0xFFFF);
	put16(s, v >> 16);
}

std::string deflate_raw(const std::string& data) {
	z_stream z{};
	deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
	std::string out(deflateBound(&z, static_cast<uLong>(data.size())) + 16, '\0');
	z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
	z.avail_in = static_cast<uInt>(data.size());
	z.next_out = reinterpret_cast<Bytef*>(out.data());
	z.avail_out = static_cast<uInt>(out.size());
	deflate(&z, Z_FINISH);
	out.resize(z.total_out);
	deflateEnd(&z);
	return out;
}

std::string make_zip(const std::vector<std::pair<std::string, std::string>>& entries, bool deflated) {
	std::string zip, central;
	for (const auto& [name, data] : entries) {
		const std::string body = deflated ? deflate_raw(data) : data;
		const uint32_t crc = static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
		const uint32_t offset = static_cast<uint32_t>(zip.size());
		put32(zip, 0x04034b50);
		put16(zip, 20), put16(zip, 0), put16(zip, deflated ? 8 : 0), put16(zip, 0), put16(zip, 0);
		put32(zip, crc), put32(zip, static_cast<uint32_t>(body.size())), put32(zip, static_cast<uint32_t>(data.size()));
		put16(zip, static_cast<uint32_t>(name.size())), put16(zip, 0);
		zip += name + body;
		put32(central, 0x02014b50);
		put16(central, 20), put16(central, 20), put16(central, 0), put16(central, deflated ? 8 : 0), put16(central, 0), put16(central, 0);
		put32(central, crc), put32(central, static_cast<uint32_t>(body.size())), put32(central, static_cast<uint32_t>(data.size()));
		put16(central, static_cast<uint32_t>(name.size())), put16(central, 0), put16(central, 0), put16(central, 0), put16(central, 0);
		put32(central, 0), put32(central, offset);
		central += name;
	}
	const uint32_t cd = static_cast<uint32_t>(zip.size());
	zip += central;
	put32(zip, 0x06054b50);
	put16(zip, 0), put16(zip, 0), put16(zip, static_cast<uint32_t>(entries.size())), put16(zip, static_cast<uint32_t>(entries.size()));
	put32(zip, static_cast<uint32_t>(central.size())), put32(zip, cd), put16(zip, 0);
	return zip;
}

// ---- extraction ----

void test_pieces() {
	CHECK(xml_unescape("a &amp; b &lt;c&gt; &quot;d&quot; &apos;e&apos; &#65;&#x42; &#xE9;") == "a & b <c> \"d\" 'e' AB \xC3\xA9");
	CHECK(xml_unescape("x & y") == "x & y");
	CHECK(cell_column("A1") == 0 && cell_column("Z9") == 25 && cell_column("AA10") == 26 && cell_column("12") == -1);
	const auto f = split_delimited(R"(a,"b, with comma","say ""hi""",)", ',');
	CHECK(f.size() == 4 && f[1] == "b, with comma" && f[2] == "say \"hi\"" && f[3].empty());
	CHECK(doc_kind("x.CSV") == DocKind::Table && doc_kind("a.docx") == DocKind::Word && doc_kind("b.xlsx") == DocKind::Sheet && doc_kind("c.pptx") == DocKind::Slides &&
		doc_kind("d.pdf") == DocKind::Pdf && doc_kind("e.json") == DocKind::Text && doc_kind("f.bin") == DocKind::None);
	CHECK(needs_sidecar(DocKind::Word) && !needs_sidecar(DocKind::Table) && !needs_sidecar(DocKind::Pdf));
	// a zip: stored and deflated, names and entries
	const std::string stored = make_zip({ { "a.txt", "hello" }, { "dir/b.xml", "<x/>" } }, false);
	CHECK(zip_names(stored).size() == 2 && zip_names(stored)[1] == "dir/b.xml");
	CHECK(zip_entry(stored, "a.txt") == std::optional<std::string>("hello"));
	const std::string big(100000, 'q');
	const std::string deflated = make_zip({ { "big.txt", big } }, true);
	CHECK(deflated.size() < 2000);
	CHECK(zip_entry(deflated, "big.txt") == std::optional<std::string>(big));
	CHECK(!zip_entry(deflated, "missing.txt"));
	CHECK(zip_names("not a zip at all").empty() && !zip_entry("PK broken", "a"));
}

void test_csv() {
	std::string csv = "data;produto;valor\n";
	for (int i = 1; i <= 250; ++i) csv += "2026-01-" + std::to_string(i % 28 + 1) + ";item " + std::to_string(i) + ";" + std::to_string(i * 10) + ",5\n";
	ExtractLimits limits;
	limits.max_lines = 5;
	const auto e = extract_text(DocKind::Table, "vendas.csv", csv, limits);
	CHECK(e && e->truncated);
	CHECK(e && has(e->text, "vendas.csv: CSV, 3 columns, 250 rows below the header"));
	CHECK(e && has(e->text, "Columns: data, produto, valor"));
	CHECK(e && has(e->text, "item 5;50,5") && !has(e->text, "item 6;"));
	CHECK(e && has(e->text, "… 245 more rows"));
	// a quoted newline stays in its record; a BOM goes; a TSV
	const auto q = extract_text(DocKind::Table, "q.csv", "\xEF\xBB\xBF" "a,b\n\"x\ny\",2\n3,4\n");
	CHECK(q && has(q->text, "2 rows below the header") && has(q->text, "Columns: a, b"));
	const auto t = extract_text(DocKind::Table, "t.tsv", "c1\tc2\n1\t2\n");
	CHECK(t && has(t->text, "TSV, 2 columns, 1 row below") && has(t->text, "```tsv"));
	// text: its head, the rest counted
	std::string log;
	for (int i = 0; i < 300; ++i) log += "line " + std::to_string(i) + "\n";
	const auto l = extract_text(DocKind::Text, "app.log", log);
	CHECK(l && has(l->text, "line 199\n") && !has(l->text, "line 200\n") && has(l->text, "… 100 more lines"));
	CHECK(!extract_text(DocKind::Text, "x.txt", std::string("bin\0ary", 7)));
	// the byte cap
	ExtractLimits tiny;
	tiny.max_bytes = 100;
	const auto c = extract_text(DocKind::Text, "a.txt", std::string(5000, 'x') + "\n", tiny);
	CHECK(c && c->truncated && c->text.size() < 200 && has(c->text, "(cut"));
	CHECK(!extract_text(DocKind::Pdf, "a.pdf", "%PDF-1.4"));
}

void test_docx() {
	const std::string doc = R"(<?xml version="1.0"?><w:document xmlns:w="w"><w:body>
		<w:p><w:pPr><w:pStyle w:val="Title"/></w:pPr><w:r><w:t>Relat&#243;rio Q3</w:t></w:r></w:p>
		<w:p><w:pPr><w:pStyle w:val="Heading2"/></w:pPr><w:r><w:t>Vendas</w:t></w:r></w:p>
		<w:p><w:r><w:t xml:space="preserve">Total de </w:t></w:r><w:r><w:rPr><w:b/></w:rPr><w:t>R$ 1.200</w:t></w:r><w:r><w:tab/><w:t>ok &amp; fechado</w:t></w:r></w:p>
		<w:p><w:pPr><w:numPr><w:ilvl w:val="0"/></w:numPr></w:pPr><w:r><w:t>primeiro item</w:t></w:r></w:p>
		<w:tbl><w:tr><w:tc><w:p><w:r><w:t>Região</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>Valor</w:t></w:r></w:p></w:tc></w:tr>
		<w:tr><w:tc><w:p><w:r><w:t>Sul</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>10|20</w:t></w:r></w:p></w:tc></w:tr></w:tbl>
		<w:p/><w:p><w:r><w:t>Fim.</w:t></w:r></w:p></w:body></w:document>)";
	const std::string zip = make_zip({ { "[Content_Types].xml", "<Types/>" }, { "word/document.xml", doc } }, true);
	const auto e = extract_text(DocKind::Word, "relatorio.docx", zip);
	CHECK(e.has_value());
	if (!e) return;
	CHECK(has(e->text, "# Relat\xC3\xB3rio Q3\n"));
	CHECK(has(e->text, "## Vendas\n"));
	CHECK(has(e->text, "Total de R$ 1.200\tok & fechado\n"));
	CHECK(has(e->text, "- primeiro item\n"));
	CHECK(has(e->text, "| Região | Valor |\n| --- | --- |\n| Sul | 10\\|20 |"));
	CHECK(has(e->text, "Fim."));
	CHECK(!extract_text(DocKind::Word, "x.docx", make_zip({ { "other.xml", "<a/>" } }, false)));
}

void test_xlsx() {
	const std::string workbook = R"(<workbook><sheets><sheet name="Vendas" sheetId="1" r:id="rId1"/><sheet name="Vazia" sheetId="2" r:id="rId2"/></sheets></workbook>)";
	const std::string rels = R"(<Relationships><Relationship Id="rId1" Target="worksheets/sheet1.xml"/><Relationship Id="rId2" Target="/xl/worksheets/sheet2.xml"/></Relationships>)";
	const std::string strings = R"(<sst><si><t>Produto</t></si><si><t>Qtd</t></si><si><r><t>Caf</t></r><r><t>&#233;</t></r></si><si><t>Ch&#225;</t><rPh><t>X</t></rPh></si></sst>)";
	std::string sheet = R"(<worksheet><sheetData><row r="1"><c r="A1" t="s"><v>0</v></c><c r="B1" t="s"><v>1</v></c><c r="D1" t="inlineStr"><is><t>Nota</t></is></c></row>)";
	sheet += R"(<row r="2"><c r="A2" t="s"><v>2</v></c><c r="B2"><v>3</v></c><c r="C2" t="b"><v>1</v></c><c r="D2" t="str"><f>A1</f><v>calc</v></c></row>)";
	sheet += R"(<row r="3"><c r="A3" t="s"><v>3</v></c><c r="B3"><v>4.5</v></c></row>)";
	for (int r = 4; r <= 10; ++r) sheet += std::format(R"(<row r="{}"><c r="A{}"><v>{}</v></c></row>)", r, r, r);
	sheet += "</sheetData></worksheet>";
	const std::string zip = make_zip({ { "xl/workbook.xml", workbook }, { "xl/_rels/workbook.xml.rels", rels }, { "xl/sharedStrings.xml", strings },
		{ "xl/worksheets/sheet1.xml", sheet }, { "xl/worksheets/sheet2.xml", "<worksheet><sheetData/></worksheet>" } }, true);
	ExtractLimits limits;
	limits.max_rows = 4;
	const auto e = extract_text(DocKind::Sheet, "vendas.xlsx", zip, limits);
	CHECK(e.has_value());
	if (!e) return;
	CHECK(has(e->text, "## Sheet: Vendas\n"));
	CHECK(has(e->text, "| Produto | Qtd |  | Nota |"));
	CHECK(has(e->text, "| Caf\xC3\xA9 | 3 | TRUE | calc |"));
	CHECK(has(e->text, "| Ch\xC3\xA1 | 4.5 |"));
	CHECK(!has(e->text, "| X") && !has(e->text, "| 9 |"));
	CHECK(has(e->text, "more rows") && e->truncated);
	CHECK(has(e->text, "## Sheet: Vazia\n\n(empty)"));
}

void test_pptx() {
	auto slide = [](const std::string& a, const std::string& b) {
		return "<p:sld><p:cSld><p:spTree><p:sp><p:txBody><a:p><a:r><a:t>" + a + "</a:t></a:r></a:p><a:p><a:r><a:t>" + b +
			"</a:t></a:r></a:p></p:txBody></p:sp></p:spTree></p:cSld></p:sld>";
	};
	const std::string zip = make_zip({ { "ppt/slides/slide10.xml", slide("Dez", "fim") }, { "ppt/slides/slide2.xml", slide("Dois", "meio") },
		{ "ppt/slides/slide1.xml", slide("Plano &amp; metas", "Q4") } }, false);
	const auto e = extract_text(DocKind::Slides, "deck.pptx", zip);
	CHECK(e.has_value());
	if (!e) return;
	CHECK(has(e->text, "## Slide 1\n\nPlano & metas\nQ4\n"));
	const size_t s1 = e->text.find("## Slide 1"), s2 = e->text.find("## Slide 2"), s10 = e->text.find("## Slide 10");
	CHECK(s1 < s2 && s2 < s10 && s10 != std::string::npos); // numbered order, not the archive's
}

// ---- the attachments' list ----

std::vector<FileAttachment> sample_files() {
	FileAttachment csv;
	csv.name = "vendas.csv";
	csv.path = "/home/u/.config/odin/attachments/k/0123/vendas.csv";
	csv.original = "/home/u/Downloads/vendas.csv";
	csv.mime = "text/csv";
	csv.size = 1234;
	csv.text = "vendas.csv: CSV, 2 columns\n";
	FileAttachment docx;
	docx.name = "my-report.docx";
	docx.path = "/proj/docs/my report.docx";
	docx.mime = attachment_mime("x.docx");
	docx.size = 40960;
	docx.text_path = "/cfg/att/k/abcd/my report.docx.md";
	docx.text = "# my report.docx (its text)\n\nHello\n";
	FileAttachment pdf;
	pdf.name = "relatorio.pdf";
	pdf.path = "/proj/relatorio.pdf";
	pdf.mime = "application/pdf";
	pdf.size = 3 * 1024 * 1024;
	return { csv, docx, pdf };
}

std::vector<ImageAttachment> sample_images() {
	ImageAttachment shot;
	shot.name = "pasted-image-1.png";
	shot.media_type = "image/png";
	shot.data = std::string(2048, 'p');
	ImageAttachment context; // an element picked in the browser: no picture, not listed
	context.name = "button";
	context.context = "## Element";
	return { shot, context };
}

void test_names() {
	CHECK(token_name("my report  final.pdf") == "my-report-final.pdf");
	CHECK(token_name("a\"@b.csv") == "ab.csv");
	CHECK(unique_token("a.csv", {}) == "a.csv");
	CHECK(unique_token("a.csv", { "a.csv", "a-2.csv" }) == "a-3.csv");
	CHECK(attachment_kind("x.xlsx") == "Excel spreadsheet" && attachment_kind("x.PDF") == "PDF" && attachment_kind("x.parquet") == "PARQUET file");
	CHECK(attachment_mime("a.csv") == "text/csv" && attachment_mime("a.unknown") == "application/octet-stream");
	CHECK(is_document("a.pdf") && is_document("a.xlsx") && is_document("a.csv") && !is_document("a.go") && !is_document("a.png"));
	CHECK(human_size(512) == "512 B" && human_size(1536) == "1.5 KB" && human_size(3 * 1024 * 1024) == "3.0 MB");
	const auto r = token_ranges("compare @vendas.csv with @relatorio.pdf. and email@vendas.csv @vendas.csvx (@vendas.csv)", { "vendas.csv", "relatorio.pdf" });
	CHECK(r.size() == 3);
	if (r.size() == 3) {
		CHECK(r[0] == std::make_pair(8, 19));
		CHECK(r[1] == std::make_pair(25, 39)); // the sentence's dot is not the token's
		CHECK(r[2].first == 76);
	}
	CHECK(file_uri("/a b/ção.csv") == "file:///a%20b/%C3%A7%C3%A3o.csv");
	CHECK(file_uri("C:/x/y.pdf") == "file:///C:/x/y.pdf");
	CHECK(in_reach("/proj/a/b.csv", "/proj", {}) && in_reach("/other/x.csv", "/proj", { "/other" }) && !in_reach("/projx/a.csv", "/proj", {}) &&
		!in_reach("/home/u/Downloads/a.csv", "/proj", { "/other" }));
	CHECK(content_hash("abc").size() == 16 && content_hash("abc") != content_hash("abd"));
}

void test_trailer() {
	const auto files = sample_files();
	const auto images = sample_images();
	const std::string text = with_attachments("compare @vendas.csv with @relatorio.pdf", files, images);
	CHECK(text.starts_with("compare @vendas.csv with @relatorio.pdf\n\n<attachments>\n"));
	CHECK(has(text, "- @pasted-image-1.png: [image 1: pasted-image-1.png] (PNG image, 2.0 KB)\n"));
	CHECK(has(text, "- @vendas.csv: @/home/u/.config/odin/attachments/k/0123/vendas.csv (CSV, 1.2 KB)\n"));
	CHECK(has(text, "- @my-report.docx: @\"/proj/docs/my report.docx\" (Word document, 40.0 KB); its text, extracted: @\"/cfg/att/k/abcd/my report.docx.md\"\n"));
	CHECK(has(text, "- @relatorio.pdf: @/proj/relatorio.pdf (PDF, 3.0 MB)\n"));
	CHECK(!has(text, "button"));
	CHECK(text.ends_with("</attachments>"));
	CHECK(with_attachments("plain", {}, {}) == "plain");
	// back from a transcript
	const auto split = split_attachments(text);
	CHECK(split.has_value());
	if (!split) return;
	CHECK(split->text == "compare @vendas.csv with @relatorio.pdf");
	CHECK(split->files.size() == 4);
	if (split->files.size() == 4) {
		CHECK(split->files[0].name == "pasted-image-1.png" && split->files[0].image == 1 && split->files[0].path.empty());
		CHECK(split->files[1].name == "vendas.csv" && split->files[1].path == files[0].path && split->files[1].kind == "CSV" && split->files[1].size == "1.2 KB");
		CHECK(split->files[2].path == "/proj/docs/my report.docx" && split->files[2].text_path == "/cfg/att/k/abcd/my report.docx.md");
		CHECK(split->files[3].name == "relatorio.pdf" && split->files[3].kind == "PDF");
	}
	// only attachments, no words
	const auto only = split_attachments(with_attachments("", { files[2] }, {}));
	CHECK(only && only->text.empty() && only->files.size() == 1);
	// a message that merely talks about the tag is not one
	CHECK(!split_attachments("see <attachments>\n- @a: @/b (x, 1 B)\n</attachments> above"));
	CHECK(!split_attachments("no trailer here"));
}

// ---- what the engines get ----

void test_claude_message() {
	const auto files = sample_files();
	std::vector<ImageAttachment> images = { sample_images()[0] };
	const std::string line = user_message_line(with_attachments("compare @vendas.csv with @relatorio.pdf", files, images), images);
	const auto json = Json::parse(line);
	CHECK(json.has_value());
	if (!json) return;
	const Json& content = (*json)["message"]["content"];
	CHECK((*json)["type"].as_string() == "user" && content.size() == 2);
	CHECK(content[0]["type"].as_string() == "image" && content[0]["source"]["media_type"].as_string() == "image/png");
	const std::string text = content[1]["text"].as_string();
	CHECK(has(text, "[image 1: pasted-image-1.png]"));
	CHECK(has(text, "@/home/u/.config/odin/attachments/k/0123/vendas.csv"));
	CHECK(has(text, "its text, extracted: @\"/cfg/att/k/abcd/my report.docx.md\""));
	// no files, no images: the plain line as before
	CHECK(user_message_line(with_attachments("hi", {}, {}), {}) == user_message_line("hi"));
	// the transcript's line read back: the bubble's text, the chips, the picture named as sent
	Conversation c;
	c.apply_line(line);
	CHECK(c.size() == 1);
	if (c.size() != 1) return;
	const Block& b = c.blocks()[0];
	CHECK(b.kind == Block::Kind::User && b.text == "compare @vendas.csv with @relatorio.pdf");
	CHECK(b.images.size() == 1 && b.images[0]->name == "pasted-image-1.png");
	CHECK(b.files.size() == 4 && b.files[1].name == "vendas.csv" && b.files[3].path == "/proj/relatorio.pdf");
	CHECK(c.title() == "compare @vendas.csv with @relatorio.pdf");
}

std::vector<Json> sent(const Out& out) {
	std::vector<Json> v;
	for (const std::string& s : out.send)
		if (auto j = Json::parse(s)) v.push_back(*j);
	return v;
}

std::string result(int id, Json r) { return Json::object({ { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(r) } }).dump(); }

// a client whose session is open, its agent taking `caps` (promptCapabilities)
std::optional<Json> acp_prompt(const std::string& caps, std::vector<std::string>* transcript = nullptr) {
	Client client;
	client.now_iso = [] { return std::string("2026-12-22T10:00:00.000Z"); };
	engine::acp::Options o;
	o.cwd = "/proj";
	Out out;
	client.begin(o, out);
	Out o1;
	client.receive(result(0, *Json::parse(R"({"protocolVersion":1,"agentCapabilities":{"promptCapabilities":)" + caps + "}}")), o1);
	Out o2;
	client.receive(result(1, *Json::parse(R"({"sessionId":"s-1"})")), o2);
	const auto files = sample_files();
	std::vector<ImageAttachment> images = { sample_images()[0] };
	std::vector<std::pair<std::string, std::string>> encoded = { { "image/png", base64(images[0].data) } };
	Out o3;
	client.prompt(with_attachments("compare @vendas.csv with @relatorio.pdf", files, images), encoded, files, o3);
	if (transcript) *transcript = o3.transcript;
	for (const Json& m : sent(o3))
		if (m["method"].as_string() == "session/prompt") return m["params"]["prompt"];
	return std::nullopt;
}

void test_acp_prompt() {
	// embeddedContext and image: image, text, a resource_link each, the texts embedded
	std::vector<std::string> transcript;
	const auto p = acp_prompt(R"({"image":true,"embeddedContext":true})", &transcript);
	CHECK(p.has_value());
	if (p) {
		CHECK(p->size() == 1 + 1 + 3 + 2);
		CHECK((*p)[0]["type"].as_string() == "image" && (*p)[0]["mimeType"].as_string() == "image/png");
		const std::string text = (*p)[1]["text"].as_string();
		CHECK((*p)[1]["type"].as_string() == "text" && has(text, "<attachments>") && has(text, "[image 1: pasted-image-1.png]") && !has(text, "--- @vendas.csv"));
		const Json& link = (*p)[2];
		CHECK(link["type"].as_string() == "resource_link" && link["name"].as_string() == "vendas.csv" && link["mimeType"].as_string() == "text/csv" &&
			link["size"].as_int() == 1234 && link["uri"].as_string() == "file:///home/u/.config/odin/attachments/k/0123/vendas.csv");
		CHECK(has(link["description"].as_string(), "/home/u/Downloads/vendas.csv"));
		const Json& embedded = (*p)[3];
		CHECK(embedded["type"].as_string() == "resource" && embedded["resource"]["mimeType"].as_string() == "text/csv" &&
			has(embedded["resource"]["text"].as_string(), "CSV, 2 columns"));
		CHECK((*p)[4]["type"].as_string() == "resource_link" && (*p)[4]["uri"].as_string() == "file:///proj/docs/my%20report.docx");
		CHECK((*p)[5]["type"].as_string() == "resource" && (*p)[5]["resource"]["mimeType"].as_string() == "text/markdown" &&
			(*p)[5]["resource"]["uri"].as_string() == "file:///cfg/att/k/abcd/my%20report.docx.md");
		CHECK((*p)[6]["type"].as_string() == "resource_link" && (*p)[6]["name"].as_string() == "relatorio.pdf"); // a pdf: the link only
	}
	// the transcript keeps the text with its list (a replay shows the chips), not the embedded texts
	bool kept = false;
	for (const std::string& l : transcript) {
		if (!has(l, "\"type\":\"user\"")) continue;
		kept = has(l, "<attachments>") && !has(l, "CSV, 2 columns");
		Conversation c;
		c.apply_line(l);
		CHECK(c.size() == 1 && c.blocks()[0].files.size() == 4 && c.blocks()[0].text == "compare @vendas.csv with @relatorio.pdf");
	}
	CHECK(kept);
	// no embeddedContext, no image: the links, the texts in the prompt's text
	const auto q = acp_prompt(R"({})");
	CHECK(q.has_value());
	if (q) {
		CHECK(q->size() == 1 + 3);
		const std::string text = (*q)[0]["text"].as_string();
		CHECK((*q)[0]["type"].as_string() == "text");
		CHECK(has(text, "--- @vendas.csv (/home/u/.config/odin/attachments/k/0123/vendas.csv) ---\nvendas.csv: CSV, 2 columns\n--- end of @vendas.csv ---"));
		CHECK(has(text, "--- @my-report.docx (/cfg/att/k/abcd/my report.docx.md) ---"));
		CHECK(!has(text, "--- @relatorio.pdf"));
		for (size_t i = 1; i < q->size(); ++i) CHECK((*q)[i]["type"].as_string() == "resource_link");
	}
}

} // namespace

int main() {
	test_pieces();
	test_csv();
	test_docx();
	test_xlsx();
	test_pptx();
	test_names();
	test_trailer();
	test_claude_message();
	test_acp_prompt();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
