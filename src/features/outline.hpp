// Symbols of the current file: the File Outline panel (right), the mini
// OUTLINE / SYMBOLS list under the explorer, the breadcrumb symbol, go to
// definition (heuristic, workspace-wide, as goto_def.odin) and the jump list.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "editor/document.hpp"

#include <Raven.h>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

namespace lsp {
class LocationPanel;
}

enum class SymbolKind { Package, Import, Type, Func, Const, Var, Field };

struct Symbol {
	std::string name, detail; // detail: "struct", "proc", a field's type...
	SymbolKind kind = SymbolKind::Func;
	int line = 0;
	int depth = 0; // 0 top level, 1 member of the type above
};

class Outline : public Module {
public:
	explicit Outline(EditorApp& app);
	~Outline() override;
	void init() override;

	void refresh(); // the current document changed (callers debounce typing)
	const std::vector<Symbol>& symbols() const { return symbols_; }
	// the enclosing top-level symbol of a line of the current document, "" if none (O(log n))
	std::string symbol_at_line(int line) const;
	// the symbols of a text in a language (also used by the palette's @ mode); sorted by line
	static std::vector<Symbol> parse(std::string_view text, std::string_view language);

	// Mod+click / F12: one definition opens, several are listed in the peek sheet, on the
	// definition itself its references; the language server's answer, else guess_definition()
	void goto_definition();
	// without a language server (or when it found nothing): the symbols of the workspace's files
	void guess_definition();
	// the language server's references, else every whole-word use in the workspace
	void find_references();
	void jump_push();
	void jump_back();
	void jump_forward();

	// OUTLINE / SYMBOLS in the sidebar (nothing while the user hides it: Settings › Sidebar)
	void rebuild_mini();

private:
	// what the kind buttons keep
	enum class KindFilter { All, Types, Funcs, Consts };

	struct Jump {
		fs::path path;
		TextPos pos;
	};
	struct Definition {
		fs::path path;
		int line = 0;
		int column = 0;
		std::string preview;
	};

	void apply(std::vector<Symbol> symbols, Rid editor, const std::string& file_label);
	void rebuild_views();
	bool passes_filter(const Symbol& symbol) const;
	void set_kind_filter(KindFilter filter);
	void move_to(const Symbol& symbol, bool focus);
	void show_definitions(const std::string& word, std::vector<Definition> results);
	void open_definition(const Definition& definition);
	bool jump_to(const Jump& jump);
	bool current_jump(Jump& out) const;

	static void on_selected(Rid tree, Rid item, void* user_data);
	static void on_activated(Rid tree, Rid item, void* user_data);
	static void on_filter_changed(Rid input, const char* text, void* user_data);

	Rid tree_ = R_INVALID_ID, mini_ = R_INVALID_ID, filter_ = R_INVALID_ID;
	Rid count_ = R_INVALID_ID, mini_file_ = R_INVALID_ID;
	std::vector<Symbol> symbols_;
	std::vector<int> top_lines_;   // lines of the top-level symbols, sorted (symbol_at_line)
	std::vector<int> top_index_;   // their indexes in symbols_
	Rid editor_ = R_INVALID_ID;    // the document the symbols belong to
	int generation_ = 0;           // drops late results of a background parse
	std::string filter_text_;
	KindFilter kind_ = KindFilter::All;
	Timer filter_timer_;
	bool moving_ = false;          // set while the program selects a tree item

	std::vector<Jump> back_, forward_;
	bool jumping_ = false;

	int definition_generation_ = 0;
	int references_generation_ = 0;
};

} // namespace ed
