// The setup of the engines and the bots' models (engine_grid.hpp)
#include "team/engine_grid.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "engine/engine.hpp"
#include "engine/engine_detect.hpp"
#include "engine/engine_picker.hpp"
#include "flow/flow_center.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <cstdio>
#include <format>

namespace ed {

namespace {

std::string esc(std::string_view text) {
	std::string out;
	for (char c : text) out += c == '<' ? std::string("&lt;") : c == '>' ? std::string("&gt;") : c == '&' ? std::string("&amp;") : c == '"' ? std::string("&quot;") : std::string(1, c);
	return out;
}

std::vector<team::ModelEntry> choices_of(EditorApp& app, const std::string& engine) {
	std::vector<team::EngineModel> listed;
	for (const auto& m : app.flows().models_of(engine)) listed.push_back({ m.value, m.label, m.resolved });
	const engine::EngineProfile* p = engine::Registry::get().engine(engine).profile_of();
	return p ? team::model_entries(engine, listed, p->models, p->model_aliases) : team::model_entries(engine, listed);
}

} // namespace

EngineGridSheet::EngineGridSheet(EditorApp& app, Team& team) : app_(app), team_(team) {}

EngineGridSheet::~EngineGridSheet() { *alive_ = false; }

bool EngineGridSheet::is_open() const { return modal_ && modal_->visible(); }

bool EngineGridSheet::build() {
	if (root_ != R_INVALID_ID) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Engines and models", "sparkle", "engine_grid.content");
	modal_->set_size_policy("engine_grid", 0.62f, 0.72f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "engine_grid.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	body_ = find_widget(root_, "eg.body");
	head_ = find_widget(root_, "eg.head");
	note_ = find_widget(root_, "eg.note");
	back_ = find_widget(root_, "eg.back");
	next_ = find_widget(root_, "eg.next");
	on_click(find_widget(root_, "eg.cancel"), [this] { modal_->close(); });
	on_click(back_, [this] { back(); });
	on_click(next_, [this] {
		if (step_ == 0) next();
		else save();
	});
	return true;
}

void EngineGridSheet::open() {
	if (!build()) return;
	step_ = 0;
	engines_ = team::suggested_engines(team_.members(), team_.run_facts());
	before_ = grid_ = {};
	render_engines();
	modal_->open();
	if (!listening_) {
		listening_ = true;
		// an engine listed its models meanwhile: the popups have them, what was picked stays
		app_.flows().on_models([this, alive = std::weak_ptr<bool>(alive_)](const std::string& engine) {
			const auto a = alive.lock();
			if (!a || !*a || !is_open() || step_ != 1 || std::find(engines_.begin(), engines_.end(), engine) == engines_.end()) return;
			read_cells();
			render_grid();
		});
	}
	engine::Detector::get().refresh(engine::Registry::get().profiles(), [this, alive = std::weak_ptr<bool>(alive_)] {
		const auto a = alive.lock();
		if (!a || !*a || !is_open() || step_ != 0) return;
		read_engines();
		render_engines();
	});
}

// ---- first: which engines ----

void EngineGridSheet::render_engines() {
	Rwidget_clear_children(head_);
	Rwidget_clear_children(body_);
	boxes_.clear();
	cells_.clear();
	set_visible(head_, false);
	set_visible(back_, false);
	Rbutton_set_text(next_, "Next");
	set_text(find_widget(root_, "eg.title"), "Which engines do you want to use?");
	set_text(find_widget(root_, "eg.intro"), "Pick one or several. Every bot and skill works on every engine you pick; next you choose the model each bot uses on each of them.");
	engine::Registry& reg = engine::Registry::get();
	const std::vector<engine::EngineProfile> profiles = reg.profiles();
	const engine::EnginePicker picker = engine::EnginePicker::make(profiles, engine::Detector::get().all(), reg.default_id());
	for (const bool there : { true, false }) {
		for (size_t i = 0; i < picker.items().size() && i < profiles.size(); ++i) {
			const engine::PickerItem& item = picker.items()[i];
			const bool installed = reg.engine(item.id).available();
			if (installed != there || (!installed && !profiles[i].legacy.empty())) continue;
			const bool on = std::find(engines_.begin(), engines_.end(), item.id) != engines_.end();
			std::string xml = std::format(R"x(<Border Class="card" Padding="12,8"><VBox Spacing="3"><HBox Spacing="8"><Checkbox Name="on" Slot.VAlign="Center"{}>{}</Checkbox>)x",
				installed ? "" : R"( IsEnabled="false")", esc(item.name));
			if (item.is_default) xml += R"x(<Border Class="chip" Padding="6,0" Slot.VAlign="Center"><Label FontSize="10" Class="t-violet">IN USE</Label></Border>)x";
			xml += R"x(<Spacer Slot.Fill="1"/></HBox>)x";
			xml += std::format(R"x(<Label Class="{}" FontSize="11" Wrap="true" Slot.Padding="24,0,0,0">{}</Label>)x", !installed ? "muted" : item.hint.empty() ? "dim" : "t-amber",
				esc(!installed ? "Not installed" + (item.hint.empty() ? std::string() : ": " + item.hint)
					: item.hint.empty() ? std::string("Installed")
										: "Not signed in: " + item.hint + ". Its bots run on the session's engine until then."));
			xml += "</VBox></Border>";
			const Rid card = Rwidget_create_from_xml(xml.c_str(), xml.size());
			if (card == R_INVALID_ID) continue;
			Rwidget_add_child(body_, card);
			const Rid box = find_widget(card, "on");
			Rcheckbox_set_checked(box, on && installed ? R_TRUE : R_FALSE);
			if (installed) boxes_.emplace_back(item.id, box);
		}
	}
	set_text(note_, "Step 1 of 2");
}

void EngineGridSheet::read_engines() {
	if (step_ != 0) return;
	engines_.clear();
	for (const auto& [id, box] : boxes_)
		if (Rcheckbox_is_checked(box)) engines_.push_back(id);
}

void EngineGridSheet::next() {
	read_engines();
	if (engines_.empty()) {
		set_text(note_, "Pick at least one engine");
		return;
	}
	const team::EngineGrid kept = std::move(grid_); // what was picked before Back
	step_ = 1;
	before_ = team::make_grid(team_.members(), engines_, team_.run_facts(), [this](const std::string& e) { return choices_of(app_, e); });
	grid_ = before_;
	team::carry_picks(kept, grid_);
	// each engine asked for its models again, in the background (the popups fill when it answers)
	for (const std::string& e : engines_) app_.flows().models_of(e, true);
	render_grid();
}

void EngineGridSheet::back() {
	read_cells();
	step_ = 0;
	render_engines();
}

// ---- then: each bot's model on each of them ----

void EngineGridSheet::render_grid() {
	// the lists as they are now; what the popups say stays
	const team::EngineGrid picked = grid_;
	before_ = team::make_grid(team_.members(), engines_, team_.run_facts(), [this](const std::string& e) { return choices_of(app_, e); });
	grid_ = before_;
	team::carry_picks(picked, grid_);
	Rwidget_clear_children(head_);
	Rwidget_clear_children(body_);
	boxes_.clear();
	cells_.clear();
	set_visible(head_, true);
	set_visible(back_, true);
	Rbutton_set_text(next_, "Save");
	set_text(find_widget(root_, "eg.title"), "Which model does each bot use?");
	set_text(find_widget(root_, "eg.intro"), "One model per engine: a bot takes the one of the engine it runs on. Default is the engine's own default model.");
	std::string head = R"x(<HBox Spacing="8"><Label Class="section" Width="180" Slot.VAlign="Center">BOT</Label>)x";
	std::string waiting;
	for (const team::GridColumn& c : grid_.columns) {
		head += std::format(R"x(<Label Slot.Fill="1" Slot.Padding="9,0,0,0" Slot.VAlign="Center" FontSize="13">{}</Label>)x", esc(c.name));
		if (app_.flows().models_state(c.engine).loading) waiting += (waiting.empty() ? "" : ", ") + c.name;
	}
	head += "</HBox>";
	if (const Rid h = Rwidget_create_from_xml(head.c_str(), head.size()); h != R_INVALID_ID) Rwidget_add_child(head_, h);
	for (const team::GridRow& r : grid_.rows) {
		const std::string prefers = r.prefers.empty() ? std::string("session's engine") : "prefers " + engine::Registry::get().short_name(r.prefers);
		std::string xml = std::format(
			R"x(<Border Class="plate" Padding="10,6"><HBox Spacing="8"><HBox Spacing="8" Width="180" Slot.VAlign="Center"><Image Name="img" Width="28" Height="28" Slot.VAlign="Center"/>)x"
			R"x(<VBox Spacing="0" Slot.Fill="1" Slot.VAlign="Center"><Label Wrap="false">{}</Label><Label Class="dim" FontSize="10" Wrap="false">{}</Label></VBox></HBox>)x",
			esc(r.name), esc(prefers));
		for (size_t i = 0; i < grid_.columns.size(); ++i)
			xml += std::format(R"x(<ComboBox Name="m{}" Slot.Fill="1" Slot.VAlign="Center" Tooltip="{} on {}"/>)x", i, esc(r.name), esc(grid_.columns[i].name));
		xml += "</HBox></Border>";
		cells_.emplace_back();
		const Rid row = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (row == R_INVALID_ID) continue;
		Rwidget_add_child(body_, row);
		if (const Rid img = find_widget(row, "img"); img != R_INVALID_ID) Rimage_set_texture(img, team_.texture(r.mascot, r.color));
		for (size_t i = 0; i < grid_.columns.size(); ++i) {
			const Rid combo = find_widget(row, std::format("m{}", i).c_str());
			for (const team::ModelEntry& m : grid_.columns[i].choices) Rcombo_box_add_item(combo, m.label.c_str());
			Rcombo_box_set_selected(combo, std::max(team::model_index(grid_.columns[i].choices, r.models[i]), 0));
			cells_.back().push_back(combo);
		}
	}
	set_text(note_, waiting.empty() ? std::string("Step 2 of 2") : std::format("Step 2 of 2 \xC2\xB7 asking {} for models\xE2\x80\xA6", waiting));
}

void EngineGridSheet::read_cells() {
	for (size_t r = 0; r < cells_.size() && r < grid_.rows.size(); ++r) {
		for (size_t c = 0; c < cells_[r].size() && c < grid_.columns.size(); ++c) {
			const int at = Rcombo_box_get_selected(cells_[r][c]);
			const auto& choices = grid_.columns[c].choices;
			if (at >= 0 && static_cast<size_t>(at) < choices.size()) grid_.rows[r].models[c] = choices[static_cast<size_t>(at)].value;
		}
	}
}

void EngineGridSheet::save() {
	read_cells();
	const std::vector<team::GridChange> changes = team::grid_changes(before_, grid_);
	team_.set_picked_engines(engines_);
	std::string failed;
	for (const team::GridChange& c : changes) {
		std::string error;
		if (!team_.set_models(c.bot, std::nullopt, c.models, error)) failed += (failed.empty() ? "" : "; ") + c.bot + ": " + error;
	}
	if (!failed.empty()) {
		set_text(note_, "Not saved: " + failed);
		return;
	}
	std::string names;
	for (const std::string& e : engines_) names += (names.empty() ? "" : ", ") + engine::Registry::get().short_name(e);
	app_.status("Team: your bots run on {}{}", names, changes.empty() ? std::string() : std::format("; models saved for {} bot{}", changes.size(), changes.size() == 1 ? "" : "s"));
	modal_->close();
}

void EngineGridSheet::on_click(Rid button, std::function<void()> fn) {
	if (button == R_INVALID_ID) return;
	hits_.push_back(std::make_unique<Hit>(Hit{ std::move(fn) }));
	Rbutton_set_clicked_callback(button, &EngineGridSheet::on_hit, hits_.back().get());
}

void EngineGridSheet::on_hit(Rid, void* user_data) {
	auto fn = static_cast<Hit*>(user_data)->fn;
	post_ui([fn] { fn(); });
}

void EngineGridSheet::test(const std::string& command) {
	if (command.empty() || command == "open") open();
	else if (command.starts_with("pick:")) {
		const std::string ids = "+" + command.substr(5) + "+";
		for (const auto& [id, box] : boxes_) Rcheckbox_set_checked(box, ids.find("+" + id + "+") != std::string::npos ? R_TRUE : R_FALSE);
	} else if (command == "next") next();
	else if (command == "back") back();
	else if (command == "save") save();
	else if (command.starts_with("set:")) {
		const std::string rest = command.substr(4);
		const size_t a = rest.find(':'), b = a == std::string::npos ? a : rest.find(':', a + 1);
		if (b == std::string::npos) return;
		const std::string bot = rest.substr(0, a), engine = rest.substr(a + 1, b - a - 1), model = rest.substr(b + 1);
		for (size_t r = 0; r < cells_.size() && r < grid_.rows.size(); ++r)
			for (size_t c = 0; c < cells_[r].size(); ++c) {
				if (grid_.rows[r].bot != bot || grid_.columns[c].engine != engine) continue;
				const int at = team::model_index(grid_.columns[c].choices, model == "default" ? std::string() : model);
				if (at >= 0) Rcombo_box_set_selected(cells_[r][c], at);
				else std::fprintf(stderr, "[engine-grid] no model %s on %s\n", model.c_str(), engine.c_str());
			}
	} else if (command == "dump") {
		read_engines();
		read_cells();
		std::string on;
		for (const std::string& e : engines_) on += (on.empty() ? "" : ",") + e;
		std::fprintf(stderr, "[engine-grid] open=%d step=%d engines=%s\n", is_open() ? 1 : 0, step_, on.c_str());
		for (const team::GridRow& r : grid_.rows) {
			std::string cells;
			for (size_t c = 0; c < grid_.columns.size() && c < r.models.size(); ++c)
				cells += " " + grid_.columns[c].engine + "=" + (r.models[c].empty() ? std::string("default") : r.models[c]);
			std::fprintf(stderr, "[engine-grid] row %s%s\n", r.bot.c_str(), cells.c_str());
		}
	}
}

} // namespace ed
