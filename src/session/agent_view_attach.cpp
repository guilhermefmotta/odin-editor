// The session tab's attachments (session/attachments): files attached to the next message (chips
// above the composer, "@name" tokens painted as pills in it), the @ list's attachment rows, the
// tests' hooks. The images' own chips stay in agent_view.cpp (show_attachments calls add_file_chips).
#include "session/agent_view.hpp"

#include "app/editor_app.hpp"
#include "browser/browser.hpp"
#include "browser/design.hpp"
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "hub/hub.hpp"
#include "remote/routing.hpp"
#include "session/attachments.hpp"
#include "session/doc_extract.hpp"
#include "session/image_preview.hpp"
#include "session/mention_picker.hpp"
#include "workspace/file_kind_ui.hpp"

#include <algorithm>
#include <cstdio>
#include <format>

namespace ed::session {

namespace {

constexpr size_t kMaxEmbeddedText = 100u * 1024u; // the text an ACP agent gets embedded, per file

std::string xml_text(std::string_view text) {
	std::string out;
	for (const char c : text) {
		switch (c) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		default: out += c;
		}
	}
	return out;
}

std::string short_name(const std::string& s, size_t max) {
	if (s.size() <= max) return s;
	size_t cut = max - 1;
	while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
	return s.substr(0, cut) + "\xE2\x80\xA6";
}

// a file made ready to send (worker): copied when the session does not reach it, its text extracted
struct Prepared {
	FileAttachment file;
	std::string error;
};

Prepared prepare(const fs::path& path, FileAttachment file, const fs::path& session_dir, const fs::path& cwd, const std::vector<std::string>& reach) {
	Prepared out;
	std::string bytes;
	if (!files::read(path, bytes)) {
		out.error = std::format("{}: cannot be read", path.filename().string());
		return out;
	}
	file.size = bytes.size();
	const std::string hash = content_hash(bytes);
	const fs::path dir = session_dir / hash;
	std::error_code ec;
	const std::string name = path.filename().string();
	if (in_reach(path, cwd, reach)) {
		file.path = files::generic(path);
	} else {
		// one copy per content (the same file attached twice, or two names of it: one copy)
		const fs::path dest = dir / name;
		if (!fs::exists(dest, ec)) {
			fs::create_directories(dir, ec);
			if (!files::write(dest, bytes)) {
				out.error = std::format("{}: cannot be copied for the session ({})", name, files::generic(dir));
				return out;
			}
		}
		file.path = files::generic(dest);
		file.original = files::generic(path);
	}
	const DocKind kind = doc_kind(path);
	if (needs_sidecar(kind)) {
		// the text next to the copy, made once per content (it is the cache)
		const fs::path side = dir / (name + ".md");
		std::string text;
		if (!files::read(side, text) || text.empty()) {
			if (std::optional<Extracted> e = extract_text(kind, name, bytes)) {
				text = std::format("# {} (its text, extracted by Odin)\n\n{}", name, e->text);
				fs::create_directories(dir, ec);
				if (!files::write(side, text)) text.clear();
			}
		}
		if (!text.empty()) {
			file.text_path = files::generic(side);
			file.text = text.size() > kMaxEmbeddedText ? text.substr(0, kMaxEmbeddedText) + "\n… (cut)\n" : text;
		}
	} else if (kind == DocKind::Text || kind == DocKind::Table) {
		ExtractLimits limits;
		limits.max_bytes = kMaxEmbeddedText;
		if (std::optional<Extracted> e = extract_text(kind, name, bytes, limits)) file.text = std::move(e->text);
	}
	out.file = std::move(file);
	return out;
}

} // namespace

std::vector<std::string> AgentView::attachment_names() const {
	std::vector<std::string> names;
	for (const ImageAttachment& a : attachments_)
		if (!a.data.empty() && a.context.empty()) names.push_back(token_name(a.name));
	for (const PendingFile& f : attached_files_) names.push_back(f.file.name);
	return names;
}

void AgentView::composer_cleared() {
	if (mentions_) mentions_->hide();
	update_tokens();
}

std::string AgentView::pasted_image_name() const {
	const std::vector<std::string> taken = attachment_names();
	int n = 1;
	while (std::find(taken.begin(), taken.end(), std::format("pasted-image-{}.png", n)) != taken.end()) ++n;
	return std::format("pasted-image-{}.png", n);
}

std::string AgentView::attach_file(const fs::path& path) {
	std::error_code ec;
	if (fs::is_directory(path, ec)) return {};
	if (!image_media_type(path).empty()) {
		std::string error;
		std::optional<ImageAttachment> image = image_from_file(path, error);
		if (!image) {
			app_.toast().show(Toast::Kind::Error, error);
			return {};
		}
		add_attachment(std::move(*image));
		show_attachments();
		update_tokens();
		return token_name(attachments_.back().name);
	}
	const uintmax_t size = fs::file_size(path, ec);
	if (ec) {
		app_.toast().show(Toast::Kind::Error, path.filename().string() + ": cannot be read");
		return {};
	}
	if (size > kMaxAttachmentBytes) {
		app_.toast().show(Toast::Kind::Error, std::format("{} is {}: attachments go up to {} (point the bot to the file's path instead)",
			path.filename().string(), human_size(size), human_size(kMaxAttachmentBytes)));
		return {};
	}
	PendingFile pending;
	pending.id = ++next_file_id_;
	pending.file.name = unique_token(token_name(path.filename().string()), attachment_names());
	pending.file.mime = attachment_mime(path);
	pending.file.size = size;
	pending.file.path = files::generic(path);
	const std::string name = pending.file.name;
	const int id = pending.id;
	attached_files_.push_back(std::move(pending));
	show_attachments();
	update_tokens();
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, id, path, file = attached_files_.back().file, dir = session_attachments_dir(key_), cwd = session_->cwd(), reach = session_->add_dirs()] {
		auto done = std::make_shared<Prepared>(prepare(path, file, dir, cwd, reach));
		post_ui([this, alive, id, done, original = files::generic(path)] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			const auto it = std::find_if(attached_files_.begin(), attached_files_.end(), [&](const PendingFile& f) { return f.id == id; });
			if (it == attached_files_.end()) return; // removed meanwhile
			if (!done->error.empty()) {
				app_.toast().show(Toast::Kind::Error, done->error);
				attached_files_.erase(it);
			} else {
				it->file = std::move(done->file);
				it->ready = true;
				remember_attachment(original);
			}
			show_attachments();
			update_tokens();
		});
	});
	return name;
}

void AgentView::add_file_chips() {
	file_buttons_.clear();
	file_opens_.clear();
	if (attachments_box_ == R_INVALID_ID) return;
	for (const PendingFile& f : attached_files_) {
		const std::string name = fs::path(f.file.path).filename().string();
		std::string kind_xml = file_kind_label_xml(name, 12.0f);
		if (kind_xml.empty()) kind_xml = R"(<Label Class="dim" FontSize="11" Slot.VAlign="Center" MinWidth="22" TextAlign="Center">FILE</Label>)";
		std::string detail = attachment_kind(fs::path(f.file.path)) + " \xC2\xB7 " + human_size(f.file.size);
		if (!f.ready) detail = "Preparing\xE2\x80\xA6";
		else if (!f.file.text_path.empty()) detail += " \xC2\xB7 text extracted";
		std::string tip = f.file.original.empty() ? f.file.path : f.file.original + "\n(sent as a copy: " + f.file.path + ")";
		const std::string xml = std::format(
			R"xml(<Border Class="plate" Padding="8,4,2,4" Tooltip="{}">
				<HBox Spacing="6">
					<Button Name="open" Style="Flat" Padding="0" Tooltip="Preview">
						<HBox Spacing="8">
							<Border Width="30" Height="40" Class="plate">{}</Border>
							<VBox Spacing="2" Slot.VAlign="Center">
								<Label FontSize="12" Wrap="false">@{}</Label>
								<Label Class="dim" FontSize="11" Wrap="false">{}</Label>
							</VBox>
						</HBox>
					</Button>
					<Button Name="remove" Style="Flat" Tooltip="Remove" Slot.VAlign="Top">×</Button>
				</HBox>
			</Border>)xml",
			xml_text(tip), kind_xml, xml_text(short_name(f.file.name, 32)), xml_text(detail));
		const Rid chip = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (chip == R_INVALID_ID) continue;
		Rwidget_add_child(attachments_box_, chip);
		const Rid remove = find_widget(chip, "remove");
		file_buttons_.push_back(remove);
		Rbutton_set_clicked_callback(remove, &AgentView::on_file_removed, this);
		const Rid open = find_widget(chip, "open");
		file_opens_.push_back(open);
		Rbutton_set_clicked_callback(open, &AgentView::on_file_clicked, this);
	}
}

void AgentView::on_file_removed(Rid button, void* user_data) {
	auto* self = static_cast<AgentView*>(user_data);
	const auto it = std::find(self->file_buttons_.begin(), self->file_buttons_.end(), button);
	if (it == self->file_buttons_.end()) return;
	const auto index = static_cast<size_t>(it - self->file_buttons_.begin());
	if (index < self->attached_files_.size()) self->attached_files_.erase(self->attached_files_.begin() + static_cast<std::ptrdiff_t>(index));
	// the chips are rebuilt after this click has returned (the button is one of them)
	std::weak_ptr<bool> alive = self->alive_;
	post_ui([self, alive] {
		if (const auto a = alive.lock(); a && *a) {
			self->show_attachments();
			self->update_tokens();
		}
	});
}

void AgentView::on_file_clicked(Rid button, void* user_data) {
	auto* self = static_cast<AgentView*>(user_data);
	const auto it = std::find(self->file_opens_.begin(), self->file_opens_.end(), button);
	if (it == self->file_opens_.end()) return;
	const auto index = static_cast<size_t>(it - self->file_opens_.begin());
	if (index < self->attached_files_.size()) self->open_attachment(self->attached_files_[index].file.name);
}

bool AgentView::open_attachment(const std::string& name) {
	for (size_t i = 0; i < attachments_.size(); ++i) {
		if (attachments_[i].data.empty() || token_name(attachments_[i].name) != name) continue;
		if (i < attachment_refs_.size()) open_image(attachment_refs_[i]);
		return true;
	}
	for (const PendingFile& f : attached_files_) {
		if (f.file.name != name) continue;
		const fs::path path(f.file.path);
		// csv / pdf / Office: the Hub's preview; anything else in an editor tab
		if (!app_.hub().preview(path)) app_.docs().open(path);
		return true;
	}
	return false;
}

void AgentView::update_tokens() {
	if (composer_ == R_INVALID_ID) return;
	const std::vector<std::string> names = attachment_names();
	std::vector<int> ranges;
	// the bots the message goes straight to (session/direct_route): its leading mentions and later requests'
	if (const char* all = Rtext_editor_get_text(composer_); all && std::string_view(all).find_first_not_of(" \t\n") != std::string_view::npos &&
		all[std::string_view(all).find_first_not_of(" \t\n")] == '@') {
		const std::string_view text(all);
		for (const auto& [from, to] : direct_ranges(text, direct_bots())) {
			// the offsets in the whole text -> line, column (bytes)
			const size_t nl = from == 0 ? std::string_view::npos : text.rfind('\n', static_cast<size_t>(from) - 1);
			const int line = static_cast<int>(std::count(text.begin(), text.begin() + from, '\n'));
			const int start = nl == std::string_view::npos ? 0 : static_cast<int>(nl + 1);
			ranges.push_back(line);
			ranges.push_back(from - start);
			ranges.push_back(to - start);
		}
	}
	if (!names.empty()) {
		const int lines = Rtext_editor_get_line_count(composer_);
		for (int l = 0; l < lines; ++l) {
			const char* text = Rtext_editor_get_line(composer_, l);
			if (!text) continue;
			for (const auto& [from, to] : token_ranges(text, names)) {
				ranges.push_back(l);
				ranges.push_back(from);
				ranges.push_back(to);
			}
		}
	}
	float r = 0, g = 0, b = 0, a = 1;
	Rtheme_get_color(R_COLOR_ACCENT, &r, &g, &b, &a);
	Rtext_editor_set_highlights(composer_, ranges.empty() ? nullptr : ranges.data(), static_cast<int>(ranges.size() / 3), r, g, b, Rtheme_is_dark() ? 0.32f : 0.20f);
}

bool AgentView::paste_files() {
	const char* text = Rclipboard_get_text();
	if (!text || !*text) return false;
	// every line an existing file (a path, a file:// URL): attached; anything else pastes as text
	std::vector<fs::path> paths;
	std::string_view rest(text);
	while (!rest.empty()) {
		const size_t nl = rest.find('\n');
		std::string line(rest.substr(0, nl));
		rest = nl == std::string_view::npos ? std::string_view() : rest.substr(nl + 1);
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
		if (line.empty()) continue;
		if (line.starts_with("file://")) {
			std::string decoded;
			for (size_t i = 7; i < line.size(); ++i) {
				if (line[i] == '%' && i + 2 < line.size()) {
					decoded += static_cast<char>(std::strtol(line.substr(i + 1, 2).c_str(), nullptr, 16));
					i += 2;
				} else decoded += line[i];
			}
			line = decoded;
		}
		std::error_code ec;
		const fs::path p(line);
		if (!p.is_absolute() || !fs::is_regular_file(p, ec)) return false;
		paths.push_back(p);
	}
	if (paths.empty()) return false;
	accept_files(paths);
	return true;
}

void AgentView::wire_attachments() {
	if (!mentions_) return;
	mentions_->attached = [this] { return attachment_names(); };
	mentions_->attach = [this](const fs::path& path) { return attach_file(path); };
	mentions_->reach = [this] { return session_->add_dirs(); };
	mentions_->recent = [] {
		std::vector<std::string> out;
		for (std::string& p : recent_attachments()) {
			std::error_code ec;
			if (fs::is_regular_file(fs::path(p), ec)) out.push_back(std::move(p));
		}
		return out;
	};
	mentions_->pages = [this] {
		std::vector<MentionPicker::Page> out;
		for (const auto& p : app_.browser().open_pages()) out.push_back({ p.id, p.title, p.url });
		return out;
	};
	mentions_->pick_page = [this](const MentionPicker::Page& page, const std::string& token) { attach_page(page.id, token); };
	mentions_->browse = [this] {
		std::vector<fs::path> out;
		RFileDialogDesc desc{};
		desc.parent = app_.window();
		desc.title = "Attach Files";
		desc.flags = R_FILE_DIALOG_MULTIPLE;
		const crash::UiWait ui_wait; // a native modal: no hang report while it is open
		if (Rfile_dialog_open(&desc)) {
			const int n = Rfile_dialog_get_result_count();
			for (int i = 0; i < n; ++i)
				if (const char* p = Rfile_dialog_get_result(i)) out.emplace_back(p);
			if (out.empty())
				if (const char* p = Rfile_dialog_get_result(0)) out.emplace_back(p);
		}
		return out;
	};
}

void AgentView::attach_page(uint64_t tab, const std::string& token) {
	app_.status("Reading the design of @{}\xE2\x80\xA6", token);
	std::weak_ptr<bool> alive = alive_;
	app_.browser().capture_page(tab, [this, alive, token](browser::Browser::PageCapture capture) {
		if (alive.expired()) return;
		if (!capture.error.empty()) {
			app_.toast().show(Toast::Kind::Error, std::format("@{}: {}", token, capture.error));
			return;
		}
		// the full HTML where the engine reads the session's attachments (not for a remote session:
		// its engine runs elsewhere, the chip's words and picture still go)
		std::string html_path;
		if (!files::is_remote(session_->cwd())) {
			const std::string html = browser::design_html(capture.docs);
			const fs::path path = session_attachments_dir(key_) / "pages" / content_hash(html) / (token + ".html");
			std::error_code ec;
			fs::create_directories(path.parent_path(), ec);
			if (files::write(path, html)) html_path = files::generic(path);
		}
		attach_context("@" + token + " \xC2\xB7 design", browser::design_markdown(capture.docs, token, html_path), capture.png);
		app_.status("@{}'s design goes with the message: say what to build with it and press Enter.", token);
	});
}

bool AgentView::test_attach(const std::string& what) {
	// attach:<path>  a file attached as the @ list does (its token written)
	// mention:<q>    "@q" typed at the end of the composer: the @ list's rows on stderr
	// pick:<n>       the @ list's row n chosen
	// attachments    what goes with the next message, on stderr
	// pastefiles:<p> the clipboard holds <p> as text, Mod+V
	if (what.starts_with("attach:")) {
		const std::string name = attach_file(fs::path(what.substr(7)));
		if (!name.empty()) insert_mention("@" + name + " ");
		std::fprintf(stderr, "sess:attach %s -> %s\n", what.substr(7).c_str(), name.c_str());
		return true;
	}
	if (what.starts_with("mention:")) {
		insert_mention("@" + what.substr(8));
		if (mentions_) {
			mentions_->update();
			std::fprintf(stderr, "sess:mention rows\n%ssess:mention end\n", mentions_->dump().c_str());
		}
		return true;
	}
	if (what.starts_with("pasteimage:")) { // pasteimage:WxH, a picture pasted (the clipboard's pixels, made here)
		const int w = std::max(1, std::atoi(what.c_str() + 11));
		const size_t x = what.find('x', 11);
		const int h = x == std::string::npos ? w : std::max(1, std::atoi(what.c_str() + x + 1));
		std::vector<unsigned char> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
		for (size_t i = 0; i < rgba.size(); i += 4) {
			const size_t p = i / 4;
			rgba[i] = static_cast<unsigned char>(240 - (p % static_cast<size_t>(w)) * 120 / static_cast<size_t>(w));
			rgba[i + 1] = static_cast<unsigned char>(90 + (p / static_cast<size_t>(w)) * 100 / static_cast<size_t>(h));
			rgba[i + 2] = 60;
			rgba[i + 3] = 255;
		}
		std::string error;
		if (auto image = image_from_rgba(rgba.data(), w, h, pasted_image_name(), error)) {
			add_attachment(std::move(*image));
			show_attachments();
			update_tokens();
		}
		std::fprintf(stderr, "sess:pasteimage %s\n", attachments_.empty() ? "-" : attachments_.back().name.c_str());
		return true;
	}
	if (what == "send") {
		send_composer();
		return true;
	}
	if (what.starts_with("pick:")) {
		if (mentions_) mentions_->choose(std::atoi(what.c_str() + 5));
		return true;
	}
	if (what.starts_with("pastefiles:")) {
		Rclipboard_set_text(what.substr(11).c_str());
		std::fprintf(stderr, "sess:pastefiles %d\n", paste_files() ? 1 : 0);
		return true;
	}
	if (what == "attachments") {
		const char* text = composer_ != R_INVALID_ID ? Rtext_editor_get_text(composer_) : "";
		std::fprintf(stderr, "sess:attachments composer=\"%s\"\n", text ? text : "");
		for (const ImageAttachment& a : attachments_) std::fprintf(stderr, "  image %s %zu bytes\n", a.name.c_str(), a.data.size());
		for (const PendingFile& f : attached_files_)
			std::fprintf(stderr, "  file @%s ready=%d path=%s original=%s text_path=%s text=%zu\n", f.file.name.c_str(), f.ready ? 1 : 0, f.file.path.c_str(),
				f.file.original.c_str(), f.file.text_path.c_str(), f.file.text.size());
		return true;
	}
	return false;
}

} // namespace ed::session
