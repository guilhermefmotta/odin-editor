// The execution graph of a session, drawn (the Agents Board's Flow tab): flow_model's layered
// layout left to right, a card per node (the teammate's mascot, its engine / model badge, a state
// stripe and color, the elapsed time and cost, the STATUS it ended with, "×2" for a loop's rounds),
// edges as curves with their labels, loops as arcs under the cards with a round counter. Drag to
// pan, Mod+wheel (or pinch) to zoom, a click selects a node, a double click opens its session.
// It paints only when asked: a new graph revision, a pan / zoom, the selection; the elapsed times
// tick once a second only while a node runs and the view is shown (zero idle CPU).
#pragma once

#include "flow/flow_model.hpp"

#include <Raven.h>

#include <functional>
#include <string>

namespace ed {

class FlowGraphView {
public:
	// a node's face: its mascot texture and color, its display name, the engine's short name
	struct Face {
		Rid texture = R_INVALID_ID;
		float r = 0.6f, g = 0.5f, b = 0.9f;
		std::string name;
	};
	FlowGraphView();
	~FlowGraphView();
	FlowGraphView(const FlowGraphView&) = delete;
	FlowGraphView& operator=(const FlowGraphView&) = delete;

	Rid widget() const { return widget_; }
	// the graph to draw (copied); the selection kept when its node is still there
	void set_graph(const flow::Graph& graph);
	const flow::Graph& graph() const { return graph_; }
	void set_empty_text(std::string text);
	const std::string& selected() const { return selected_; }
	void select(const std::string& id, bool notify);
	// everything in view (zoom to fit, centered)
	void fit();
	// "now" for elapsed times (epoch seconds); a repaint
	void tick(int64_t now);

	std::function<Face(const flow::Node& node)> face_of;
	std::function<std::string(const std::string& engine)> engine_name;
	std::function<void(const std::string& id)> on_select;
	std::function<void(const std::string& id)> on_open;

private:
	static void paint(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int event(Rid widget, const REvent* event, void* user_data);
	void paint_card(RPainter* painter, const flow::Node& node, float x, float y) const;
	std::string hit(float local_x, float local_y) const;

	Rid widget_ = R_INVALID_ID;
	flow::Graph graph_;
	flow::Layout layout_;
	std::string selected_, hovered_, empty_text_ = "No delegation, flow or agent in this session yet.";
	float zoom_ = 1.0f, pan_x_ = 24.0f, pan_y_ = 24.0f;
	float view_w_ = 0.0f, view_h_ = 0.0f;
	bool dragging_ = false, moved_ = false, fitted_ = false, user_moved_ = false;
	float drag_x_ = 0.0f, drag_y_ = 0.0f;
	int64_t now_ = 0;
};

} // namespace ed
