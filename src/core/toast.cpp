#include "core/toast.hpp"

#include "app/editor_app.hpp"

namespace ed {

Toast::Toast(EditorApp& app) : app_(app) {}

bool Toast::build() {
	if (box_ != R_INVALID_ID) return true;
	// over the editor panes, in the overlay that holds the find widget
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	static const char xml[] =
		R"(<Border Class="overlay" Padding="10,8" MaxWidth="520" Visibility="Collapsed"
			Slot.HAlign="Right" Slot.VAlign="Bottom" Slot.Padding="0,0,18,18">
			<HBox Spacing="8">
				<Label Name="toast.dot" Class="t-emerald" Slot.VAlign="Center">●</Label>
				<Image Name="toast.avatar" Width="30" Height="30" Slot.VAlign="Center" Visibility="Collapsed"/>
				<Label Name="toast.text" Wrap="true" Slot.Fill="1" Slot.VAlign="Center"/>
				<Button Name="toast.button" Style="Flat" Slot.VAlign="Center" Visibility="Collapsed"/>
			</HBox>
		</Border>)";
	box_ = Rwidget_create_from_xml(xml, sizeof(xml) - 1);
	if (box_ == R_INVALID_ID) return false;
	Rwidget_add_child(overlay, box_);
	label_ = Rwidget_find(box_, "toast.text");
	button_ = Rwidget_find(box_, "toast.button");
	dot_ = Rwidget_find(box_, "toast.dot");
	avatar_ = Rwidget_find(box_, "toast.avatar");
	Rbutton_set_clicked_callback(button_, &Toast::on_clicked, this);
	return true;
}

void Toast::show_as(Rid avatar, Kind kind, const std::string& text, const std::string& button, std::function<void()> on_button, double seconds) {
	show(kind, text, button, std::move(on_button), seconds);
	// a teammate's message: its mascot instead of the dot
	if (avatar != R_INVALID_ID && avatar_ != R_INVALID_ID) {
		Rimage_set_texture(avatar_, avatar);
		set_visible(avatar_, true);
		set_visible(dot_, false);
	}
}

void Toast::show(Kind kind, const std::string& text, const std::string& button, std::function<void()> on_button, double seconds) {
	if (!build()) {
		app_.status("{}", text);
		return;
	}
	set_text(label_, text.size() > 400 ? text.substr(0, 397) + "..." : text);
	set_visible(avatar_, false);
	set_visible(dot_, true);
	set_class(dot_, "t-emerald", kind == Kind::Info);
	set_class(dot_, "t-red", kind == Kind::Error);
	on_button_ = std::move(on_button);
	set_text(button_, button);
	set_visible(button_, !button.empty() && on_button_);
	set_visible(box_, true);
	// an error with a button waits longer: there is something to click
	timer_.start(kind == Kind::Error && !button.empty() ? seconds * 2.0 : seconds, false, [this] { hide(); });
	app_.status("{}", text.substr(0, text.find('\n')));
}

void Toast::hide() {
	timer_.cancel();
	set_visible(box_, false);
}

void Toast::on_clicked(Rid, void* user_data) {
	auto* self = static_cast<Toast*>(user_data);
	auto callback = self->on_button_;
	self->hide();
	if (callback) callback();
}

} // namespace ed
