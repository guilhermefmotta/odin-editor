#include "session/lanes.hpp"

#include "session/session_history.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::session {

std::string lane_key(const std::string& session, const std::string& engine) { return session + "#" + engine; }

std::pair<std::string, std::string> split_lane_key(std::string_view key) {
	const size_t at = key.rfind('#');
	if (at == std::string_view::npos) return { std::string(key), {} };
	return { std::string(key.substr(0, at)), std::string(key.substr(at + 1)) };
}

LaneBook::LaneBook(std::vector<LaneRecord> lanes) : lanes_(std::move(lanes)) {
	bool found = false;
	for (LaneRecord& l : lanes_) {
		l.primary = l.primary && !found;
		found = found || l.primary;
	}
	if (!found && !lanes_.empty()) lanes_.front().primary = true;
}

const LaneRecord* LaneBook::find(const std::string& engine) const {
	const auto it = std::find_if(lanes_.begin(), lanes_.end(), [&](const LaneRecord& l) { return l.engine == engine; });
	return it == lanes_.end() ? nullptr : &*it;
}

LaneRecord* LaneBook::find(const std::string& engine) { return const_cast<LaneRecord*>(std::as_const(*this).find(engine)); }

const LaneRecord& LaneBook::primary() const {
	static const LaneRecord none;
	const auto it = std::find_if(lanes_.begin(), lanes_.end(), [](const LaneRecord& l) { return l.primary; });
	return it == lanes_.end() ? none : *it;
}

LaneRecord& LaneBook::primary() {
	const auto it = std::find_if(lanes_.begin(), lanes_.end(), [](const LaneRecord& l) { return l.primary; });
	if (it != lanes_.end()) return *it;
	lanes_.emplace_back();
	lanes_.back().primary = true;
	return lanes_.back();
}

bool LaneBook::add(const std::string& engine, const std::string& model, const std::string& mode) {
	if (engine.empty() || find(engine)) return false;
	LaneRecord l;
	l.engine = engine;
	l.model = model;
	l.mode = mode;
	l.synced = 0;
	l.primary = lanes_.empty();
	lanes_.push_back(std::move(l));
	return true;
}

std::optional<LaneRecord> LaneBook::remove(const std::string& engine) {
	const auto it = std::find_if(lanes_.begin(), lanes_.end(), [&](const LaneRecord& l) { return l.engine == engine; });
	if (it == lanes_.end() || lanes_.size() < 2) return std::nullopt;
	LaneRecord gone = std::move(*it);
	lanes_.erase(it);
	if (gone.primary) lanes_.front().primary = true;
	return gone;
}

bool LaneBook::make_primary(const std::string& engine) {
	const LaneRecord* l = find(engine);
	if (!l || l->primary) return false;
	for (LaneRecord& x : lanes_) x.primary = x.engine == engine;
	return true;
}

void LaneMirror::known(const Conversation& lane) {
	seen_.clear();
	for (const Block& b : lane.blocks())
		if (b.lane.empty()) seen_[b.uid] = b.revision;
}

bool LaneMirror::sync(const Conversation& lane, Conversation& screen, const std::string& engine, const std::string& key, const std::string& asks) {
	std::unordered_map<uint64_t, size_t> at; // the screen's blocks, looked up only when something changed
	bool changed = false;
	for (const Block& b : lane.blocks()) {
		if (!b.lane.empty() || b.kind == Block::Kind::User || b.kind == Block::Kind::Pick || b.uid == 0) continue;
		const auto seen = seen_.find(b.uid);
		if (seen != seen_.end() && seen->second == b.revision) continue;
		if (at.empty())
			for (size_t i = 0; i < screen.size(); ++i) at[screen.blocks()[i].uid] = i;
		Block copy = b;
		copy.lane = engine;
		if (copy.kind == Block::Kind::Approval && copy.forward_key.empty()) {
			copy.forward_key = key;
			copy.forward_id = b.request_id;
			copy.request_id = "fwd:" + key + ":" + b.request_id;
			copy.agent = b.agent.empty() ? asks : asks + " \xC2\xB7 " + b.agent;
		}
		const auto shown = at.find(b.uid);
		if (shown != at.end()) {
			Block& mine = screen.block(shown->second);
			copy.collapsed = mine.collapsed; // opened / closed by the user
			copy.revision = mine.revision + 1;
			mine = std::move(copy);
		} else if (seen == seen_.end()) {
			copy.revision = 0;
			at[b.uid] = screen.size();
			screen.append_foreign(std::move(copy));
		} // else: taken off the screen since (Edit Context): not shown again
		seen_[b.uid] = b.revision;
		changed = true;
	}
	return changed;
}

size_t position_after(const std::vector<Block>& blocks, uint64_t uid, bool* gone) {
	if (gone) *gone = false;
	if (uid == 0) return 0;
	for (size_t i = blocks.size(); i-- > 0;)
		if (blocks[i].uid == uid) return i + 1;
	if (gone) *gone = true;
	return 0;
}

uint64_t uid_before(const std::vector<Block>& blocks, size_t position) {
	position = std::min(position, blocks.size());
	return position == 0 ? 0 : blocks[position - 1].uid;
}

size_t skip_known(const std::vector<Block>& blocks, size_t position, const std::string& lane) {
	for (; position < blocks.size(); ++position) {
		const Block& b = blocks[position];
		if (!history_kept(b) || b.kind == Block::Kind::Result || (b.origin.kind == Block::Origin::Kind::Engine && b.origin.engine == lane)) continue;
		if (b.kind == Block::Kind::User && std::find(b.to.begin(), b.to.end(), lane) != b.to.end()) continue;
		break;
	}
	return position;
}

std::vector<Block> seed_range(const std::vector<Block>& blocks, const std::string& lane, uint64_t sending, const std::vector<std::string>& working, size_t& next) {
	size_t end = blocks.size();
	for (size_t i = blocks.size(); i-- > 0;) {
		const Block& b = blocks[i];
		if (sending != 0 ? b.uid != sending
						 : b.kind != Block::Kind::User || (!b.to.empty() && std::find(b.to.begin(), b.to.end(), lane) == b.to.end()))
			continue;
		end = i;
		break;
	}
	size_t stop = 0;
	for (; stop < end; ++stop) {
		const Block& b = blocks[stop];
		const bool writing = b.state == Block::State::Running && (b.kind == Block::Kind::Tool || (b.kind == Block::Kind::Text && b.streamed));
		if (writing && std::find(working.begin(), working.end(), b.origin.engine) != working.end()) break;
	}
	std::vector<Block> out(blocks.begin(), blocks.begin() + static_cast<std::ptrdiff_t>(stop));
	Block message;
	message.kind = Block::Kind::User;
	out.push_back(std::move(message));
	next = stop;
	return out;
}

std::vector<std::string> pick_lanes(std::string_view text, const LaneBook& lanes, std::vector<std::string>* unknown) {
	std::vector<std::string> out;
	auto take = [&](const std::string& engine) {
		if (std::find(out.begin(), out.end(), engine) == out.end()) out.push_back(engine);
	};
	std::string word;
	auto flush = [&] {
		if (word.empty()) return;
		if (word == "all" || word == "*") {
			for (const LaneRecord& l : lanes.all()) take(l.engine);
		} else if (lanes.find(word)) {
			take(word);
		} else if (unknown) {
			unknown->push_back(word);
		}
		word.clear();
	};
	for (char c : text) {
		if (c == ',' || c == '+' || c == ' ' || c == '\t' || c == '\n') flush();
		else word += c;
	}
	flush();
	return out;
}

std::string text_mark(std::string_view text) {
	while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r' || text.back() == '\t')) text.remove_suffix(1);
	if (text.empty()) return {};
	uint64_t h = 1469598103934665603ull; // FNV-1a: the same in every build (it is kept in sessions.tsv)
	for (unsigned char c : text) h = (h ^ c) * 1099511628211ull;
	return std::format("{:016x}", h);
}

namespace {

bool one_of(std::string_view word, std::string_view list) { // " a b c "
	return !word.empty() && list.find(" " + std::string(word) + " ") != std::string_view::npos;
}

constexpr std::string_view kEditVerbs =
	" add adjust apply build bump change clean cleanup convert correct create delete do drop edit extract fix format implement improve inline insert "
	"install introduce make merge migrate modify move optimize optimise port refactor remove rename reorder replace revert rewrite set simplify split "
	"translate turn update upgrade use wire wrap write "
	"adicione adiciona adicionar ajuste ajusta ajustar altere altera alterar apague apaga apagar aplique aplica aplicar arrume arruma arrumar atualize "
	"atualiza atualizar coloque coloca colocar conserte conserta consertar converta converte converter corrija corrige corrigir crie cria criar edite "
	"edita editar escreva escreve escrever exclua exclui excluir extraia extrai extrair fa\xC3\xA7" "a faz fazer implemente implementa implementar instale "
	"instala instalar limpe limpa limpar melhore melhora melhorar migre migra migrar mova move mover mude muda mudar otimize otimiza otimizar refatore "
	"refatora refatorar reescreva reescreve reescrever remova remove remover renomeie renomeia renomear simplifique simplifica simplificar substitua "
	"substitui substituir tire tira tirar traduza traduz traduzir troque troca trocar ";
// a sentence that starts so asks, whatever verbs come after
constexpr std::string_view kAsks =
	" how what why which where when who whose is are was were does did should has have "
	"como que qual quais quando onde quem porque quanto quantos existe tem ser\xC3\xA1 ";
// said before the verb
constexpr std::string_view kBefore =
	" please pls now then also just so ok okay and or can could would will you i we want need to let's lets go ahead all both each of "
	"por favor agora depois tamb\xC3\xA9m ent\xC3\xA3o e ou pode poderia podem voc\xC3\xAA voc\xC3\xAAs quero queria preciso que vamos ";

} // namespace

bool told_to_edit(std::string_view text) {
	size_t at = 0;
	while (at < text.size()) {
		// a sentence (a line of a list is one), then its parts
		size_t end = at;
		while (end < text.size() && text[end] != '\n' && text[end] != '!' && text[end] != ';' && text[end] != ':' &&
			!((text[end] == '.' || text[end] == '?') && (end + 1 == text.size() || text[end + 1] == ' ' || text[end + 1] == '\n')))
			++end;
		const std::string_view sentence = text.substr(at, end - at);
		at = end + 1;
		std::vector<std::string> words; // "," a part's end
		std::string word;
		auto flush = [&] {
			if (!word.empty()) words.push_back(std::move(word));
			word.clear();
		};
		for (const char c : sentence) {
			const auto u = static_cast<unsigned char>(c);
			if (std::isalnum(u) || u >= 0x80 || c == '\'' || c == '_' || c == '/' || (c == '.' && !word.empty()) || (c == '-' && !word.empty())) word += static_cast<char>(u < 0x80 ? std::tolower(u) : u);
			else {
				flush();
				if (c == ',') words.push_back(",");
			}
		}
		flush();
		if (words.empty() || one_of(words.front(), kAsks) || (words.front() == "o" && words.size() > 1 && words[1] == "que") ||
			(words.front() == "por" && words.size() > 1 && words[1] == "que"))
			continue;
		bool start = true; // where a part's verb would be
		for (const std::string& w : words) {
			if (w == "," || w == "and" || w == "then" || w == "e" || w == "depois") {
				start = true;
				continue;
			}
			if (!start) continue;
			if (one_of(w, kEditVerbs) && !(w == "do" && &w != &words.back() && *(&w + 1) == "not")) return true;
			start = one_of(w, kBefore);
		}
	}
	return false;
}

LaneFolders default_folders(const FolderFacts& facts, std::string_view text) {
	if (!facts.git || facts.lanes < 2 || facts.plan || facts.setting == "never") return LaneFolders::Same;
	if (facts.setting == "always" || told_to_edit(text)) return LaneFolders::Worktrees;
	return LaneFolders::Same;
}

} // namespace ed::session
