#include "workspace/conflict_sheet.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "session/agent_view.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "team/team.hpp"
#include "workspace/change_ledger.hpp"
#include "workspace/conflict_model.hpp"
#include "workspace/review_model.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspace_roots.hpp"
#include "workspace/workspaces_panel.hpp"
#include "editor/document_manager.hpp"

#include <cstdio>
#include <cstdlib>
#include <format>
#include <vector>

namespace ed {

namespace {

std::string esc(std::string_view s) {
	std::string o;
	o.reserve(s.size());
	for (char ch : s) {
		if (ch == '&') o += "&amp;";
		else if (ch == '<') o += "&lt;";
		else if (ch == '>') o += "&gt;";
		else if (ch == '"') o += "&quot;";
		else if (ch == '\t') o += "    ";
		else o += ch;
	}
	return o;
}

std::string lines_text(const std::vector<std::string>& lines) {
	if (lines.empty()) return "(nothing)";
	std::string s;
	for (size_t i = 0; i < lines.size() && i < 40; ++i) s += (i ? "\n" : "") + lines[i];
	if (lines.size() > 40) s += std::format("\n\xE2\x80\xA6 {} more lines", lines.size() - 40);
	return s;
}

std::string join_lines(const std::vector<std::string>& lines) {
	std::string s;
	for (size_t i = 0; i < lines.size(); ++i) s += (i ? "\n" : "") + lines[i];
	return s;
}

} // namespace

struct ConflictSheet::Impl {
	EditorApp& app;
	std::unique_ptr<ModalPanel> modal;
	Rid body = R_INVALID_ID, list = R_INVALID_ID, head_a = R_INVALID_ID, head_b = R_INVALID_ID, note = R_INVALID_ID;
	Rid apply = R_INVALID_ID, cancel = R_INVALID_ID, ask_a = R_INVALID_ID, ask_b = R_INVALID_ID;
	struct PartUi {
		Rid take_a = R_INVALID_ID, take_b = R_INVALID_ID, both = R_INVALID_ID, edit = R_INVALID_ID, editor = R_INVALID_ID;
	};
	std::vector<PartUi> ui;
	wsconflict::Compare doc;
	std::string workspace, path, rel, label_a, label_b, session_a, session_b;

	explicit Impl(EditorApp& a) : app(a) {}

	std::string bot_name(const wsledger::Writer& w) const {
		const session::SessionRecord* r = app.sessions().find_record(w.session);
		const std::string agent = !w.bot.empty() ? w.bot : r ? r->agent : std::string();
		if (const team::Teammate* t = app.team().find(agent.empty() ? std::string("maestro") : agent); t && !t->name.empty()) return t->name;
		if (!agent.empty()) return agent;
		return r ? std::string("Maestro") : std::string("a session");
	}

	bool build() {
		if (modal) return true;
		const Rid find = app.widget("findwidget");
		const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
		if (overlay == R_INVALID_ID) return false;
		modal = std::make_unique<ModalPanel>(overlay, files::generic(app.ui_dir()), "Compare Writers", "git-merge", "conflict.content");
		modal->set_size_policy("conflict", 0.80f, 0.80f);
		static const char kXml[] = R"xml(<VBox Spacing="0">
	<HBox Spacing="12" Slot.Padding="16,10,16,6">
		<Label Class="caption" Slot.Fill="1">Base</Label>
		<Label Name="conflict.head.a" Class="caption" Slot.Fill="1">A</Label>
		<Label Name="conflict.head.b" Class="caption" Slot.Fill="1">B</Label>
	</HBox>
	<Separator/>
	<ScrollBox Slot.Fill="1"><VBox Name="conflict.list" Spacing="10" Slot.Padding="16,10,16,10"/></ScrollBox>
	<Separator/>
	<HBox Spacing="8" Slot.Padding="16,10,16,12">
		<Label Name="conflict.note" Class="dim" Slot.VAlign="Center" Slot.Fill="1" Wrap="true"></Label>
		<Button Name="conflict.ask.a" Tooltip="Send the conflict to A's bot to resolve in the file">Ask A</Button>
		<Button Name="conflict.ask.b" Tooltip="Send the conflict to B's bot to resolve in the file">Ask B</Button>
		<Button Name="conflict.cancel">Cancel</Button>
		<Button Name="conflict.apply" Style="Primary" Tooltip="Write the file as chosen (only if nothing changed it since)">Apply</Button>
	</HBox>
</VBox>)xml";
		body = Rwidget_create_from_xml(kXml, sizeof(kXml) - 1);
		if (body == R_INVALID_ID) return false;
		Rwidget_add_child(modal->content(), body);
		Rslot_set_fill(body, 1.0f);
		list = find_widget(body, "conflict.list");
		head_a = find_widget(body, "conflict.head.a");
		head_b = find_widget(body, "conflict.head.b");
		note = find_widget(body, "conflict.note");
		apply = find_widget(body, "conflict.apply");
		cancel = find_widget(body, "conflict.cancel");
		ask_a = find_widget(body, "conflict.ask.a");
		ask_b = find_widget(body, "conflict.ask.b");
		for (Rid b : { apply, cancel, ask_a, ask_b })
			if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, &Impl::on_button, this);
		return true;
	}

	static void on_button(Rid button, void* user_data) {
		auto* self = static_cast<Impl*>(user_data);
		post_ui([self, button] {
			if (button == self->apply) self->write();
			else if (button == self->cancel) self->modal->close();
			else if (button == self->ask_a) self->ask(true);
			else if (button == self->ask_b) self->ask(false);
			else {
				for (size_t i = 0; i < self->ui.size(); ++i) {
					const PartUi& p = self->ui[i];
					const int n = static_cast<int>(i);
					if (button == p.take_a) self->take(n, wsconflict::Choice::A);
					else if (button == p.take_b) self->take(n, wsconflict::Choice::B);
					else if (button == p.both) self->take(n, wsconflict::Choice::Both);
					else if (button == p.edit) self->edit(n, {});
					else continue;
					return;
				}
			}
		});
	}

	// the edited parts' text from their editors
	void collect() {
		for (size_t i = 0; i < ui.size() && i < doc.parts.size(); ++i) {
			if (doc.parts[i].choice != wsconflict::Choice::Edited || ui[i].editor == R_INVALID_ID) continue;
			const char* t = Rtext_editor_get_text(ui[i].editor);
			doc.parts[i].edited = t ? t : "";
		}
	}

	void take(int n, wsconflict::Choice c) {
		collect();
		wsconflict::choose(doc, n, c);
		fill();
	}

	void edit(int n, const std::string& text) {
		collect();
		if (n < 0 || n >= static_cast<int>(doc.parts.size())) return;
		const wsconflict::Part& p = doc.parts[static_cast<size_t>(n)];
		std::string start = text;
		if (start.empty()) { // the part as chosen now
			std::vector<std::string> lines = p.choice == wsconflict::Choice::A ? p.a : p.b;
			if (p.choice == wsconflict::Choice::Both) {
				lines = p.a;
				lines.insert(lines.end(), p.b.begin(), p.b.end());
			}
			start = p.choice == wsconflict::Choice::Edited ? p.edited : join_lines(lines);
		}
		wsconflict::choose(doc, n, wsconflict::Choice::Edited, start);
		fill();
	}

	void fill() {
		if (list == R_INVALID_ID) return;
		Rwidget_clear_children(list);
		ui.assign(doc.parts.size(), {});
		Rlabel_set_text(head_a, std::format("A \xC2\xB7 {}", label_a).c_str());
		Rlabel_set_text(head_b, std::format("B \xC2\xB7 {} (the file now)", label_b).c_str());
		int k = 0;
		for (size_t i = 0; i < doc.parts.size(); ++i) {
			const wsconflict::Part& p = doc.parts[i];
			const bool conflict = p.conflict;
			k += conflict ? 1 : 0;
			const std::string title = conflict ? std::format("Conflict {} \xC2\xB7 line {}", k, p.base_line + 1)
				: std::format("{} \xC2\xB7 line {}", p.by_a && p.by_b ? "Same change" : p.by_a ? "A's change" : "B's change", p.base_line + 1);
			auto primary = [&](wsconflict::Choice c) { return p.choice == c ? std::string(" Style=\"Primary\"") : std::string(); };
			const std::string xml = std::format(R"xml(<VBox Class="card" Spacing="6" Slot.Padding="12,10,12,10">
	<HBox Spacing="8">
		<Label Class="{}" Slot.VAlign="Center">{}</Label>
		<Label Class="dim" Slot.VAlign="Center" Slot.Fill="1">{}</Label>
		<Button Name="p.a"{}>Take A</Button>
		<Button Name="p.b"{}>Take B</Button>
		<Button Name="p.both"{}>Take Both</Button>
		<Button Name="p.edit"{}>Edit</Button>
	</HBox>
	<HBox Spacing="12">
		<Label Name="p.t0" Class="muted" Slot.Fill="1">{}</Label>
		<Label Name="p.t1" Slot.Fill="1">{}</Label>
		<Label Name="p.t2" Slot.Fill="1">{}</Label>
	</HBox>
	<VBox Name="p.editbox"/>
</VBox>)xml",
				conflict ? "chip-amber" : "chip", esc(title), esc(std::string(wsconflict::choice_name(p.choice))), primary(wsconflict::Choice::A),
				primary(wsconflict::Choice::B), primary(wsconflict::Choice::Both), primary(wsconflict::Choice::Edited), esc(lines_text(p.base)),
				esc(lines_text(p.a)), esc(lines_text(p.b)));
			const Rid card = Rwidget_create_from_xml(xml.c_str(), static_cast<int>(xml.size()));
			if (card == R_INVALID_ID) continue;
			Rwidget_add_child(list, card);
			for (const char* t : { "p.t0", "p.t1", "p.t2" })
				if (const Rid l = find_widget(card, t); l != R_INVALID_ID) Rlabel_set_font(l, app.code_font());
			PartUi& u = ui[i];
			u.take_a = find_widget(card, "p.a");
			u.take_b = find_widget(card, "p.b");
			u.both = find_widget(card, "p.both");
			u.edit = find_widget(card, "p.edit");
			for (Rid b : { u.take_a, u.take_b, u.both, u.edit })
				if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, &Impl::on_button, this);
			if (p.choice == wsconflict::Choice::Edited) {
				const Rid box = find_widget(card, "p.editbox");
				u.editor = Rtext_editor_create(p.edited.c_str());
				Rtext_editor_set_font(u.editor, app.code_font(), static_cast<float>(app.config().font_size));
				Rtext_editor_set_text(u.editor, p.edited.c_str());
				Rwidget_add_child(box, u.editor);
				Rwidget_set_min_size(u.editor, 0.0f, 110.0f);
			}
		}
		const int left = doc.conflicts();
		Rlabel_set_text(note, (doc.parts.empty() ? std::string("A and B are the same: nothing to choose.")
			: std::format("{} \xC2\xB7 {} part{}, {} conflicting. Apply writes the file only if it is still B.", rel, doc.parts.size(),
				doc.parts.size() == 1 ? "" : "s", left)).c_str());
	}

	bool open(const std::string& file) {
		WorkspaceChanges& changes = app.workspace_changes();
		workspace = app.workspaces().active_id();
		const wsledger::Ledger& l = changes.fresh_ledger(workspace);
		const wsledger::Entry* e = l.find(file);
		if (!e) {
			app.status("{} is not one of this workspace's changes.", file);
			return false;
		}
		const auto pair = wsledger::conflict_pair(*e);
		if (!pair) {
			app.status("Nothing to compare: {} has no two writers with a snapshot.", file);
			return false;
		}
		std::optional<std::string> base;
		if (e->base == wsledger::Base::Blob) base = changes.baseline(workspace, e->blob);
		else if (e->base == wsledger::Base::Absent) base = std::string();
		const std::optional<std::string> a = changes.baseline(workspace, pair->first.after);
		const std::optional<std::string> b = wsfiles::read_small(fs::path(file));
		if (!base || !a || !b) {
			app.status("Cannot compare {}: its baseline or a writer's snapshot is not kept (too big or binary).", file);
			return false;
		}
		if (!build()) return false;
		path = file;
		std::vector<std::string> roots;
		for (const WorkspaceRoot& r : app.workspace().roots().list()) roots.push_back(files::generic(r.path));
		rel = wsreview::place_of(file, roots).rel;
		label_a = bot_name(pair->first);
		label_b = bot_name(pair->second);
		session_a = pair->first.session;
		session_b = pair->second.session;
		doc = wsconflict::build(*base, *a, *b);
		modal->set_subtitle(rel);
		fill();
		if (!modal->visible()) modal->open();
		return true;
	}

	void write() {
		collect();
		const std::optional<std::string> now = wsfiles::read_small(fs::path(path));
		if (!now || *now != doc.b) {
			app.status("{} changed since the compare opened: nothing written. Open Compare again.", rel);
			std::fprintf(stderr, "[test] conflict: refused (file changed)\n");
			return;
		}
		const std::string result = doc.result();
		WorkspaceChanges& changes = app.workspace_changes();
		const std::string summary = wsconflict::summary(doc, label_a, label_b);
		if (result != *now) {
			changes.editor_before(fs::path(path));
			if (!files::write(fs::path(path), result)) {
				app.status("Cannot write {}.", rel);
				return;
			}
			changes.editor_after(fs::path(path));
			app.docs().reload_changed();
		}
		changes.resolved(workspace, path, summary);
		std::fprintf(stderr, "[test] conflict: applied %s (%s)\n", rel.c_str(), summary.c_str());
		app.status("Resolved {}: {}", rel, summary);
		modal->close();
	}

	void ask(bool to_a) {
		collect();
		const std::string& key = to_a ? session_a : session_b;
		session::AgentView* v = key.empty() ? nullptr : app.sessions().session_view(key);
		if (!v && !key.empty() && app.sessions().find_record(key)) {
			app.sessions().open_session(key);
			v = app.sessions().session_view(key);
		}
		const std::string& name = to_a ? label_a : label_b;
		if (!v || !v->deliver(wsconflict::bot_message(doc, rel, label_a, label_b))) {
			app.status("{}'s session is gone: start it again, then Ask.", name);
			return;
		}
		app.workspace_changes().resolved(workspace, path, std::format("sent to {} to resolve", name));
		std::fprintf(stderr, "[test] conflict: asked %s (%s)\n", name.c_str(), key.c_str());
		app.status("Sent the conflict in {} to {}.", rel, name);
		modal->close();
	}
};

ConflictSheet::ConflictSheet(EditorApp& app) : impl_(std::make_unique<Impl>(app)) {}
ConflictSheet::~ConflictSheet() = default;

ConflictSheet& ConflictSheet::of(EditorApp& app) {
	static ConflictSheet* sheet = new ConflictSheet(app); // lives as long as the app (never torn down mid-frame)
	return *sheet;
}

bool ConflictSheet::open(const std::string& path) { return impl_->open(path); }
bool ConflictSheet::is_open() const { return impl_->modal && impl_->modal->visible(); }

void ConflictSheet::test(const std::string& what) {
	Impl& m = *impl_;
	if (what.starts_with("open:")) {
		open(what.substr(5));
		return;
	}
	if (!is_open()) {
		std::fprintf(stderr, "conflict: not open\n");
		return;
	}
	if (what == "dump") {
		m.collect();
		std::fprintf(stderr, "conflict: %s A=%s B=%s parts=%zu conflicts=%d\n", m.rel.c_str(), m.label_a.c_str(), m.label_b.c_str(), m.doc.parts.size(),
			m.doc.conflicts());
		for (size_t i = 0; i < m.doc.parts.size(); ++i)
			std::fprintf(stderr, "conflict:   [%zu] line=%d conflict=%d choice=%s\n", i, m.doc.parts[i].base_line + 1, m.doc.parts[i].conflict ? 1 : 0,
				std::string(wsconflict::choice_name(m.doc.parts[i].choice)).c_str());
	} else if (what.starts_with("take:")) {
		const std::string arg = what.substr(5);
		const int n = std::atoi(arg.c_str());
		const std::string side = arg.substr(arg.find(':') + 1);
		m.take(n, side == "a" ? wsconflict::Choice::A : side == "both" ? wsconflict::Choice::Both : wsconflict::Choice::B);
	} else if (what.starts_with("edit:")) {
		const std::string arg = what.substr(5);
		const size_t colon = arg.find(':');
		m.edit(std::atoi(arg.c_str()), colon == std::string::npos ? std::string() : arg.substr(colon + 1));
	} else if (what == "apply") {
		m.write();
	} else if (what.starts_with("ask:")) {
		m.ask(what.substr(4) == "a");
	}
}

} // namespace ed
