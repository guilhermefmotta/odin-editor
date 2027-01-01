#include "team/squad_dialog.hpp"

#include "core/crash.hpp"
#include "core/draggable.hpp"

#include <algorithm>
#include <format>
#include <string>

namespace ed::team {

namespace {

std::string escape(std::string_view text) {
	std::string out;
	for (char c : text) {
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

// at most `bytes` bytes, never inside a UTF-8 character
std::string cut(const std::string& text, size_t bytes) {
	if (text.size() <= bytes) return text;
	while (bytes > 0 && (static_cast<unsigned char>(text[bytes]) & 0xC0) == 0x80) --bytes;
	return text.substr(0, bytes) + "\xE2\x80\xA6";
}

bool has(const std::vector<std::string>& list, const std::string& v) { return std::find(list.begin(), list.end(), v) != list.end(); }

struct Capture {
	std::vector<std::pair<Rid, std::string>> bots, skills;
	Squad* out;
};

} // namespace

std::optional<Squad> edit_squad(Rid window, const Squad& squad, const std::vector<Teammate>& bots, const std::vector<Skill>& skills) {
	std::string bot_rows, skill_rows;
	std::vector<std::string> bot_ids, skill_names;
	for (const Teammate& t : bots) {
		if (t.orchestrator || t.id.empty() || has(bot_ids, t.id)) continue;
		const std::string tip = t.description.empty() ? t.role : t.description;
		bot_rows += std::format(R"(<Checkbox Name="sq.b.{}" Text="{}" Tooltip="{}"/>)", bot_ids.size(), escape(t.name.empty() ? t.id : t.name), escape(cut(tip, 200)));
		bot_ids.push_back(t.id);
	}
	for (const Skill& s : skills) {
		if (s.name.empty() || has(skill_names, s.name)) continue;
		skill_rows += std::format(R"(<Checkbox Name="sq.s.{}" Text="{}" Tooltip="{}"/>)", skill_names.size(), escape(s.name), escape(cut(s.description, 200)));
		skill_names.push_back(s.name);
	}
	if (bot_rows.empty()) bot_rows = R"(<Label Class="muted">No bots yet: make one with + first.</Label>)";
	if (skill_rows.empty()) skill_rows = R"(<Label Class="muted">No skills found.</Label>)";
	const std::string xml = std::format(
		R"(<Border Class="overlay" Padding="16" MinWidth="520">
			<VBox Spacing="10">
				<Label TextSize="15">Team &amp; Bots ({})</Label>
				<Label Class="muted">Only the bots ticked work while this team is selected. Maestro is in every team.</Label>
				<HBox Spacing="16">
					<VBox Spacing="6" Slot.Fill="1">
						<Label Class="section">Bots</Label>
						<ScrollBox MinHeight="260" MaxHeight="360"><VBox Spacing="4" Slot.Padding="0,0,8,0">{}</VBox></ScrollBox>
					</VBox>
					<VBox Spacing="6" Slot.Fill="1">
						<Label Class="section">Skills</Label>
						<Label Class="muted" FontSize="10">None ticked: every skill.</Label>
						<ScrollBox MinHeight="240" MaxHeight="340"><VBox Spacing="4" Slot.Padding="0,0,8,0">{}</VBox></ScrollBox>
					</VBox>
				</HBox>
				<HBox Spacing="8">
					<Spacer Slot.Fill="1"/>
					<Button OnClicked="squad.cancel">Cancel</Button>
					<Button Style="Primary" OnClicked="squad.ok">Save</Button>
				</HBox>
			</VBox>
		</Border>)",
		escape(squad.name), bot_rows, skill_rows);
	const Rid content = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (content == R_INVALID_ID) return std::nullopt;
	Squad result = squad;
	Capture capture{ {}, {}, &result };
	for (size_t i = 0; i < bot_ids.size(); ++i) {
		const Rid box = Rwidget_find(content, std::format("sq.b.{}", i).c_str());
		if (box == R_INVALID_ID) continue;
		Rcheckbox_set_checked(box, has(squad.bots, bot_ids[i]) ? R_TRUE : R_FALSE);
		capture.bots.emplace_back(box, bot_ids[i]);
	}
	for (size_t i = 0; i < skill_names.size(); ++i) {
		const Rid box = Rwidget_find(content, std::format("sq.s.{}", i).c_str());
		if (box == R_INVALID_ID) continue;
		Rcheckbox_set_checked(box, has(squad.skills, skill_names[i]) ? R_TRUE : R_FALSE);
		capture.skills.emplace_back(box, skill_names[i]);
	}
	// read in the OK action, before the dialog deletes its content
	Raction_bind("squad.ok", [](Rid sender, const char*, void* user) {
		auto* c = static_cast<Capture*>(user);
		// the bots of the user no longer found (removed, another workspace's project) stay in the team
		std::vector<std::string> bots, skills;
		for (const std::string& id : c->out->bots)
			if (std::none_of(c->bots.begin(), c->bots.end(), [&](const auto& b) { return b.second == id; })) bots.push_back(id);
		for (const auto& [box, id] : c->bots)
			if (Rcheckbox_is_checked(box)) bots.push_back(id);
		for (const std::string& name : c->out->skills)
			if (std::none_of(c->skills.begin(), c->skills.end(), [&](const auto& s) { return s.second == name; })) skills.push_back(name);
		for (const auto& [box, name] : c->skills)
			if (Rcheckbox_is_checked(box)) skills.push_back(name);
		c->out->bots = std::move(bots);
		c->out->skills = std::move(skills);
		Rdialog_close(sender, 1);
	}, &capture);
	Raction_bind("squad.cancel", [](Rid sender, const char*, void*) { Rdialog_close(sender, 0); }, nullptr);
	const Draggable drag(Draggable::Kind::Dialog, content, { content });
	const crash::UiWait ui_wait; // a native modal: no hang report while it is open
	const int code = Rdialog_run(window, content);
	Raction_unbind("squad.ok");
	Raction_unbind("squad.cancel");
	if (code != 1) return std::nullopt;
	return result;
}

} // namespace ed::team
