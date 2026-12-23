# Plano: Bot Contract (contrato tipado de bots)

> Status: proposta (nenhum código alterado) · 2026-12-23 · branch de referência `feat/engine-setup`
> Escopo: formato `.bot.toml`, linter, entrevistador ("grilling"), compilação para o formato nativo de cada
> engine, enforcement em runtime pelo editor e re-injeção após compactação.
> Princípio que guia tudo: **o editor é dono do contexto, nunca a engine**. O contrato vive no editor; a engine
> recebe uma cópia compilada, e o editor a devolve sempre que a engine a perder.

---

## 1. Problema

Bots escritos em linguagem natural falham por dois motivos que o editor consegue atacar:

1. **Erro humano na escrita**: falta critério de pronto, regra vaga ("quando fizer sentido"), exceção que o bot
   não tem como verificar ("a menos que o usuário tenha pedido"), contradição entre regra e ferramenta, status sem
   requisito, loop sem limite.
2. **Perda das instruções**: a compactação resume o começo da conversa, e é justamente lá que ficam a persona
   carregada, o contrato de relatório e as regras.

### 1.1 Modos de falha concretos no código atual

| # | Onde | O que acontece hoje |
|---|------|---------------------|
| F1 | `flow::status_word` (`src/flow/flow_model.cpp:110`) | Aceita **qualquer** palavra depois de `STATUS:`. Uma palavra fora do vocabulário (`STATUS: APROVED`, `STATUS: DONE-ISH`) dá `status_kind == ""`. Em `Orchestrator::step_done` (`orchestrator.cpp:1101-1106`), sem `loop_until`/`on` o fluxo **segue em frente** (não é `error`); com `loop_until` volta e queima uma rodada de `max_rounds`. |
| F2 | `team::status_of` (`src/team/workflow.cpp:509`) vs `flow::status_word` | São dois parsers com regras diferentes: `status_of` só lê maiúsculas e cai num fallback que varre linhas soltas ("APPROVED" numa linha qualquer); `status_word` põe tudo em maiúsculas. O mesmo relatório pode dar status diferente no `subagent_viewer.cpp:175` e no orquestrador. |
| F3 | Ambos | O **último** `STATUS:` do texto vence, inclusive dentro de bloco de código ou de citação. Um revisor que cita o relatório do implementador (`STATUS: READY`) e esquece o próprio herda o status alheio. |
| F4 | `default_vocab()` / `status_kind` | As palavras padrão contam **sempre** (`OK`, `PASS`, `DONE`, `READY`...). O usuário não consegue restringir o vocabulário de um bot. |
| F5 | `flow_center.cpp:69 vocab_of` | O vocabulário é **global** (do `WorkflowProfile`), não por bot: o revisor recebe a lista com `READY` e o implementador com `APPROVED`. Nada impede o revisor de responder `READY`. |
| F6 | `flow_center.cpp:472` | O lembrete (`status_reminder`) é enviado **uma vez** e só quando falta a linha de STATUS. Seções obrigatórias nunca são verificadas, embora `parse_report` já calcule `structured`. |
| F7 | `report_contract` (`flow_model.cpp:944`) | Pede sempre Summary / Files changed / Risks / Open questions, seja qual for o papel do bot. Um revisor precisa de "Findings" com severidade; o gito, de "Commit". |
| F8 | `STATUS: BLOCKED - decisão: <x>` (o worker do skill `epic-dispatch` do usuário) | O motivo depois da palavra é descartado pelos dois parsers. Ninguém exige que ele exista. |
| F9 | `WorkflowProfile::Stage::max_rounds` | No modo adaptativo (`adaptive_maestro_prompt`) o limite vira só texto para o Maestro. Quando ele delega pelo Agent tool nativo, o editor conta (`apply_event`), mas não impõe nada. |
| F10 | Compactação | `agent_protocol.cpp:422` detecta `compact_boundary` e `AgentSession::log_compactions` só registra o evento. Em engines ACP, a persona carregada (`carried_`) e as `<instructions>` vão **na primeira mensagem do usuário** (`agent_session.cpp:399-410`, só com `fresh`), e é isso que a compactação resume. O pacote de handoff de um passo de flow (`build_package`, com o contrato de relatório) também vai no primeiro prompt: num passo longo que compacta, o bot esquece o formato e o lembrete de F6 dispara (ou não). |
| F11 | `team::lint` (`teammate.cpp:471`) | Só checa a forma: descrição curta, muitas ferramentas, instruções curtas. Não lê o conteúdo (vagueza, contradições, falta de critério de pronto). |
| F12 | `never` só em prosa | O gito diz "never force-push", mas tem `Bash` liberado. O editor já tem `ApprovalRule` com campo `teammate` (`session/approval_rules.hpp`) e não usa isso para as proibições do bot. |

---

## 2. O formato `.bot.toml`

### 2.1 Decisões de base

- **TOML**, um arquivo por bot: `<id>.bot.toml`. Não é linguagem de programação: não tem expressões nem variáveis
  além de `{{input.<nome>}}` (a mesma sintaxe de `flow::render`).
- **Parser**: o repositório **não tem parser TOML** (o `Config::load_file`, em `core/config.cpp:52`, é por linha, e
  `core/toml_edit` só edita). Proposta: `src/core/toml_read.{hpp,cpp}` lê um **subconjunto estrito** (tabelas,
  arrays de tabelas, strings básicas, literais e multilinha `"""`, inteiros, floats, bools, arrays) para `Json`,
  mais um mapa caminho → linha usado nas mensagens do lint. É o mesmo modelo de `flow/flow_yaml` (subconjunto com
  erro claro para o que falta). Alternativa em aberto: vendorizar o toml++ (§11).
- **Campos de prosa são curtos e tipados**: cada regra é um item com `id`, para o lint, o enforcement e as
  mensagens de devolução ("viola never.no-force"). Texto livre só em `notes`.
- **O contrato não substitui o `Teammate`**: ele *gera* os campos de comportamento do Teammate (id, name,
  description, tools, skills, model, engine, instructions). Os campos de "rosto" (mascot, color, tone, emoji) ficam
  numa tabela opcional `[face]`.

### 2.2 Esquema completo

Legenda: **R** obrigatório · **O** opcional · *(lint)* o linter cobra quando falta.

```toml
schema   = "odin.bot/1"     # R  string. versão do ESQUEMA; o parser recusa major desconhecido
id       = "revi"           # R  [a-z0-9-]+ (team::make_id). nome do agente na engine
name     = "Revi"           # R  nome de exibição
revision = 4                # O  int, revisão do CONTRATO (sobe a cada save que muda semântica; vai no hash)
lang     = "en"             # O  "en" | "pt-BR"... idioma do prompt compilado (padrão: o de description)
description = """..."""     # R  quando delegar a este bot (a engine lê isso). >= 40 chars (team::lint)

[goal]                      # R
statement = "..."           # R  UMA frase: o resultado, não a atividade ("Um commit enviado", não "Commitar")
non_goals = ["..."]         # O  o que parece ser do bot e não é ("não revisa código")

[[inputs]]                  # O  (lint: warn se o bot é delegável e não declara nenhuma)
name        = "files"       # R  [a-z_]+; aparece como {{input.files}}
type        = "paths"       # R  text | path | paths | diff | branch | url | bool | int | report:<bot-id>
required    = true          # O  padrão false
default     = ""            # O  string (convertida pelo tipo)
description = "..."         # R

[output]                    # R
format = "report"           # R  report (seções markdown) | free (resposta livre + STATUS) | json
max_chars = 6000            # O  relatório maior é devolvido com pedido de resumo
[[output.sections]]         # R se format = "report"
name     = "Findings"       # R  vira "## Findings"
shape    = "list"           # O  text | list | paths | line | table (o validador confere a forma)
pattern  = ""               # O  regex por item/linha (ex.: "^\\[(high|medium|low)\\] ")
required = true             # O  padrão true
none_ok  = true             # O  aceita "none"/"nenhum" (flow::empty_section)
[output.json]               # R se format = "json": chaves obrigatórias e tipos
required = { verdict = "string", findings = "array" }

[[procedure]]               # O  passos ordenados (o "como"); lintados por vagueza
text  = "Read the git context: `git status --porcelain=v2 --branch` ..."
tools = ["Bash"]            # O  ferramentas que o passo usa (lint: precisam estar em tools.allow)

[[done_when]]               # R (lint: error sem nenhum)
id      = "tests-pass"      # R
check   = "ctest passa sem falhas novas"   # R  frase verificável
verify  = "command"         # O  command | section | file_exists | git | manual (padrão manual)
command = "ctest --test-dir build-tests --output-on-failure"  # verify=command
expect  = "exit:0"          # O  exit:N | contains:<s> | not_contains:<s> | subset_of:input.<nome>
evidence = "Tests"          # O  seção do relatório que deve trazer a prova (nome de output.sections)

[[never]]                   # O (lint: warn sem nenhum quando tools inclui Bash/Edit/Write)
id      = "no-force"        # R
rule    = "Never force-push"   # R  vira texto do prompt
enforce = "deny"            # O  deny (o editor bloqueia) | prompt (só texto). padrão: deny quando há tool/pattern
tool    = "Bash"            # O  nome de ferramenta (como ApprovalRule::tool), "Edit|Write" vale
pattern = "git push*--force*"  # O  spec no formato do Claude Code (Bash(prefix:*), glob de caminho)
unless_input = "allow_force"   # O  exceção SÓ via input bool explícito (nunca "se o usuário pediu")

[[ask_when]]                # O
id   = "conflict"           # R
when = "the rebase conflicts or the push is rejected"   # R
via  = "status:BLOCKED"     # R  status:<WORD> (termina o turno) | ask_user (ferramenta odin ask_user)
reason_prefix = "conflict"  # O  o motivo deve começar assim (o orquestrador reage por prefixo)

[tools]                     # O (ausente = todas: lint warn, como team::lint)
allow  = ["Bash", "Read", "Grep", "Glob"]  # allowlist
deny   = ["WebFetch"]       # explícito (vira deny/disallowed onde a engine suporta)
mcp    = ["odin:remember"]  # servidores/ferramentas MCP permitidos
skills = ["lint"]           # Teammate::skills (checados por team::missing_skills)

[scope]                     # O (ausente = sessão inteira; lint warn se tools permite escrita)
cwd    = "session"          # session | worktree | <relativo>
read   = ["**"]             # globs relativos à raiz
write  = ["src/**", "tests/**"]
forbid = [".env*", "**/secrets/**", "**/*.pem"]   # nem ler

[budget]                    # O (lint: info sem nenhum; warn para bots com loop)
max_turns    = 30           # turnos de modelo na sessão do bot
max_tokens   = 400000
max_minutes  = 20
max_cost_usd = 2.0
on_exceeded  = "ERROR"      # status sintetizado pelo editor ao estourar

[status]                    # R
line   = "STATUS: <WORD>"   # O  formato; "STATUS: <WORD> - <reason>" habilita motivo
strict = true               # O  só palavras listadas aqui contam (desliga F4 para este bot)
[[status.words]]
word     = "APPROVED"       # R  maiúsculas, [A-Z_]+
kind     = "ok"             # R  ok | warn | error (o StatusKind existente)
means    = "no blocking finding"           # R  uma frase
aliases  = ["APROVADO"]     # O  aceitos e normalizados para `word`
requires = ["section:Findings", "evidence:tests-pass"]  # O  section:<nome> | evidence:<done_when.id> | reason | files
[[status.words]]
word = "CHANGES_REQUESTED"
kind = "warn"
means = "at least one blocking finding"
requires = ["section:Findings", "reason"]

[on.CHANGES_REQUESTED]      # O  transições (o protocolo do bot)
send_to    = "implementer"  # bot id | "user" | "caller" | "stop"
max_rounds = 3              # R quando send_to cria ciclo (lint error sem)
then       = "BLOCKED"      # O  status sintetizado quando max_rounds esgota (padrão: ERROR)
carry      = ["Findings"]   # O  seções que vão como {{feedback}}
[on.APPROVED]
send_to = "caller"

[handoff]                   # O  o que o próximo recebe deste bot
format   = "odin-report/1"  # odin-report/1 (seções) | raw
include  = ["Summary", "Findings"]
max_chars = 4000

[[examples]]                # O (lint info sem nenhum)
title  = "approves a small fix"
input  = "..."
output = """## Findings\nnone\n\nSTATUS: APPROVED"""
bad    = false              # true: contra-exemplo (o que NÃO fazer)

[engine]                    # O  (= Teammate::engine/model/persona)
engine  = ""                # "" a do chamador
model   = "sonnet"
persona = ""                # team/persona.hpp: "" | carry | native:<nome>

[face]                      # O  só editor (frontmatter do Odin, ignorado pelas engines)
emoji = "🦊"
mascot = "fox"
color = "#f97316"
tone = "normal"

notes = """Texto livre: contexto, gosto, história. Único campo sem estrutura; o lint ainda acusa vagueza aqui."""
```

### 2.3 Semântica que importa

- **Hash do contrato**: `contract_hash` = FNV-1a (o `fnv1a` de `workflow.cpp`) do JSON canônico (sem `notes`,
  `[face]` nem comentários) mais `revision`. Vai no frontmatter compilado (`odin-contract: revi@4 3f9a1c2e`) e na
  cápsula de re-injeção. Serve para detectar drift e para saber se a engine ainda tem a versão atual.
- **Status**: com `strict = true`, só `status.words` (mais aliases) valem. Isso resolve F4 e F5, porque cada bot
  tem seu vocabulário. Sem contrato, nada muda.
- **`unless_input`** substitui exceções do tipo "a menos que o usuário tenha pedido nesta requisição": o bot
  delegado não vê a requisição do usuário. A exceção vira um input `bool` que o chamador passa explicitamente.
- **Transições** (`on.*`) são o protocolo padrão do bot. Um passo de flow (`Step::on`, `loop_until`,
  `max_rounds`) que diz outra coisa **sobrescreve** o contrato, e o `flow::validate` acusa as incoerências (§6.5).

### 2.4 Versionamento

- `schema = "odin.bot/1"`: o major muda só com quebra; o minor (`odin.bot/1.1`) só acrescenta campos opcionais.
  Um campo desconhecido vira lint `warn` (não erro), para que um Odin mais velho leia contratos novos.
- `revision` é do usuário/editor: o editor incrementa ao salvar quando o hash semântico mudou. O histórico fica em
  `<config>/bots/.history/<id>/<revision>.bot.toml` (os últimos 20), o mesmo padrão de versões do Plan Review.

### 2.5 Onde vivem e precedência

| Escopo | Caminho | Observação |
|--------|---------|------------|
| Built-in | embutido (`builtin_team()` ganha contratos) | Maestro, gito, entrevistador |
| Usuário | `<config>/bots/<id>.bot.toml` (`files::config_dir()`, ao lado de `<config>/teammates`) | pessoais |
| Projeto | `<root>/.odin/bots/<id>.bot.toml` | versionável no repo; o mesmo `.odin/` dos flows |

Precedência: **projeto > usuário > built-in** para o mesmo `id`, igual a `flow::load_flows` (o posterior
substitui). Os artefatos compilados (`.claude/agents/<id>.md` etc.) são **saída**, nunca fonte: levam um cabeçalho
"gerado pelo Odin" e o hash. Um `.md` editado à mão (hash divergente) aparece como "editado fora do contrato" no
TeamWindow, com as ações *Reimportar* e *Sobrescrever* (§11).

Agentes que o Odin não fez (`Scope::User/Project/Plugin`) continuam lidos e nunca reescritos sem confirmação
(regra de `teammate.hpp`). Importar um deles cria um contrato **novo** do escopo escolhido; o original fica intacto.

---

## 3. Linter

Pure code: `src/contract/contract_lint.{hpp,cpp}` devolve `std::vector<flow::Issue>` (reusa `line`/`message`/
`error`), com um `code` estável a mais. Severidades: **E** erro (não compila nem publica), **W** aviso (compila,
aparece no editor), **I** info. O `team::lint` passa a ser um subconjunto (BC1xx) e continua valendo para bots
sem contrato.

### 3.1 Regras

| Código | Sev | Regra |
|--------|-----|-------|
| BC100 | E | Falta campo obrigatório (`schema`, `id`, `name`, `description`, `goal.statement`, `output`, `status`) |
| BC101 | E | `id` inválido (≠ `team::make_id(id)`) ou colide com outro bot do mesmo escopo |
| BC102 | W | `description` < 40 caracteres ou sem "quando usar" (herdado de `team::lint`) |
| BC103 | W | Mais de uma responsabilidade em `goal.statement` (conectivos " and ", " e ", ";" ≥ 2; heurística de `team::lint`) |
| BC110 | E | Nenhum `done_when` |
| BC111 | W | `done_when.check` não verificável: sem `verify` ≠ manual **e** sem `evidence` |
| BC112 | E | `evidence` aponta seção inexistente em `output.sections` |
| BC113 | W | `verify = "command"` sem `expect` |
| BC120 | W | **Palavra vaga** em `goal`, `procedure`, `done_when.check`, `never.rule`, `ask_when.when` (lista §3.2) |
| BC121 | I | Palavra vaga em `notes` (só info: notes é livre) |
| BC122 | W | Quantificador sem número: "alguns", "vários", "rápido", "curto", "a few", "short", "about" sem valor |
| BC123 | E | Exceção não verificável: "unless the user asked", "a menos que o usuário peça", "se o usuário quiser" (use `unless_input`) |
| BC130 | E | `procedure.tools` ou texto cita ferramenta fora de `tools.allow` (ex.: "use WebFetch" sem WebFetch) |
| BC131 | E | Contradição `never` × `tools`: `never` proíbe a única forma de cumprir um `done_when` (ex.: `done_when` verify=git + `never` "git *") |
| BC132 | E | Contradição `never` × `procedure`: o pattern de um `never.deny` casa com um comando citado num passo (ex.: deny `git config*` × passo "read `git config user.name`") |
| BC133 | W | `never` com `enforce = "deny"` sem `tool`/`pattern` (impossível impor) |
| BC134 | I | `never` redundante: a ferramenta já está fora de `tools.allow` |
| BC135 | W | `never` só em prosa (`enforce = prompt`) enquanto `tools.allow` tem `Bash` (F12) |
| BC140 | W | `tools.allow` vazio (todas) num bot que não é orquestrador |
| BC141 | W | `scope.write` ausente ou `["**"]` com ferramentas de escrita (escopo ilimitado) |
| BC142 | E | `scope.write` interseta `scope.forbid` sem ser subconjunto declarado |
| BC143 | W | Skill declarada que a engine do bot não tem (`team::missing_skills`) |
| BC150 | E | `status.words` vazio, palavra fora de `[A-Z_]+`, ou duplicada (inclui aliases) |
| BC151 | E | Nenhuma palavra `ok` **ou** nenhuma `warn`/`error` (o bot não tem como dizer "não deu") |
| BC152 | W | Status sem `requires` de `kind = ok` (pronto sem prova) |
| BC153 | E | `requires = section:X` com X fora de `output.sections`; `evidence:Y` com Y fora de `done_when` |
| BC154 | W | Status `warn`/`error` sem `reason` em `requires` (F8) |
| BC155 | E | `ask_when.via = status:W` com W fora de `status.words` |
| BC160 | E | Status **inalcançável**: palavra que nenhum `ask_when`, `done_when` ou `means` cobre e nenhuma transição consome (aviso quando só falta transição) |
| BC161 | E | `on.<W>` com W fora do vocabulário |
| BC162 | E | `send_to` aponta bot inexistente (o `flow::Known.teammates`) |
| BC163 | E | Ciclo de transições (grafo bot→bot pelos contratos carregados) sem `max_rounds` em alguma aresta do ciclo |
| BC164 | W | `max_rounds` > 10 |
| BC165 | W | `then` aponta status `ok` (esgotar rodadas não pode virar sucesso) |
| BC170 | W | Bot com transição em ciclo e sem `[budget]` |
| BC171 | E | Budget negativo ou zero explícito |
| BC180 | W | `inputs` usado no texto (`{{input.x}}`) e não declarado, ou declarado e nunca usado (I) |
| BC181 | W | `output.format = json` sem `output.json.required` |
| BC190 | I | Sem `examples` |
| BC191 | W | Exemplo cujo `output` não passa no próprio validador de relatório (§6.1) quando `bad = false` |
| BC192 | W | Texto compilado > 12k caracteres (contexto e compactação) |
| BC199 | W | Campo desconhecido (versão mais nova?) |

### 3.2 Lista de palavras vagas (inicial; em `contract_lint.cpp`, comparação sem acento e sem caixa)

- **PT**: tente, tentar, talvez, se possível, quando possível, se necessário, conforme necessário, quando fizer
  sentido, quando importar, se der, na medida do possível, de preferência, idealmente, evite (sem alternativa),
  geralmente, normalmente, às vezes, adequado, apropriado, razoável, bom, melhor, rápido, simples, alguns, vários,
  etc., e assim por diante, qualquer coisa, coisas.
- **EN**: try, attempt, maybe, perhaps, possibly, if possible, as needed, as appropriate, when it matters, when
  relevant, if necessary, should (fora de `means`), could, might, ideally, preferably, usually, generally,
  typically, sometimes, reasonable, appropriate, proper, good, nice, clean, simple, quick, some, several, a few,
  etc., and so on, whatever, stuff, when it is not obvious, about (antes de número).

Cada achado traz o trecho e uma reescrita sugerida da tabela ("try to run tests" → "run `<command>`; on failure:
STATUS: BLOCKED"). Em blocos de código e `command`, nada é lintado.

---

## 4. Grilling: o entrevistador

### 4.1 Padrão reaproveitado

O Plan Review já faz isso com o planner: `plan::grill_message` pede uma lista num formato fixo
(`- [kind] (Section: X) texto`), `plan::parse_grill` lê, `PlanCenter::grill` cria uma `Thread` por item e o modal
(`PlanReview`, `ModalPanel`) mostra. O grilling de contrato usa as mesmas três peças:

1. **Banco de perguntas determinístico**: sem modelo, a partir dos achados do lint e dos campos vazios. Toda
   pergunta tem `id`, `field` (caminho no contrato), `text` e `answer_type` (escolha, lista, número, texto curto,
   comando).
2. **Entrevistador com modelo**: reformula, faz follow-up e **propõe valores** a partir da prosa existente (um
   `.md` importado, o `notes`). Roda one-shot pelo `engine/engine_quick` (como a revisão do workflow com
   `review_instructions`), em qualquer engine instalada.
3. **Patch aplicado por código puro**: o modelo nunca reescreve o arquivo; devolve linhas de patch que o editor
   valida e aplica.

### 4.2 Protocolo com o modelo

Pedido (`contract::grill_message(contract_toml, findings, answered)`):

```
[Bot Contract] Interview me to complete this bot contract. Answer ONLY with lines in exactly these forms:
- [ask] (field: done_when) <one question for the user, with 2-4 suggested answers separated by " | ">
- [set] (field: status.words[1].requires) ["reason"]          # a TOML value you are sure of from the text
- [drop] (field: never[2]) <why it contradicts procedure[3]>
Ask at most 3 questions per round, most important first (errors before warnings). Never invent commands or paths.
```

Resposta lida por `contract::parse_grill_lines` (mesma tolerância de `plan::parse_grill`: bullets, negrito,
continuação indentada). Um `[set]` só é aplicado se o valor passar pelo tipo do campo. O usuário vê cada `[set]`
como sugestão a aceitar (nunca automático) e cada `[drop]` como confirmação.

### 4.3 Banco de perguntas (por campo fraco ou ausente)

| Gatilho | Pergunta (PT na UI; EN se `lang = en`) | Resposta → campo |
|---------|----------------------------------------|------------------|
| BC110 | "Como você sabe, sem perguntar ao bot, que ele terminou? (um comando que passa, um arquivo que existe, uma seção no relatório)" | `done_when[]` com `verify` |
| BC111 | "Qual comando prova '{check}'? O que ele precisa imprimir ou retornar?" | `verify/command/expect` |
| BC120 | "'{trecho}' é vago. Qual destas versões é a regra? {sugestões}" | reescreve o campo |
| BC123 | "'{exceção}': o bot não vê o seu pedido. Vira um parâmetro sim/não que o Maestro passa?" | `inputs[] bool` + `unless_input` |
| BC135 | "'{rule}': o editor pode bloquear isso de verdade. Qual comando ou padrão?" | `never.tool/pattern` |
| BC132 | "'{never}' bloqueia o passo '{procedure}'. Estreitar a proibição ou mudar o passo?" | um dos dois |
| BC141 | "Em quais pastas este bot pode escrever?" (árvore do workspace, multi-seleção) | `scope.write` |
| BC151/154 | "Quando der errado, o que o bot deve dizer? E o que precisa vir junto (motivo, arquivo, log)?" | `status.words[]` |
| BC160 | "'{W}' nunca acontece pelo contrato. Quando ele deve ser usado, ou apago?" | `means`/remover |
| BC163 | "{a} ↔ {b} pode girar para sempre. Quantas rodadas no máximo? E depois?" | `max_rounds`, `then` |
| BC170 | "Quanto este bot pode gastar por tarefa? (turnos, minutos)" (padrões sugeridos por papel) | `[budget]` |
| inputs vazio | "O que o bot precisa receber para começar? (arquivos, branch, relatório de outro bot)" | `inputs[]` |
| output | "O que o próximo da fila precisa ler no relatório?" (chips das seções comuns por papel) | `output.sections[]` |
| examples | "Cole um relatório bom que este bot já deu (opcional)" | `examples[]` (validado por BC191) |

Ordem: erros → avisos → infos. O loop para quando não sobra **nenhum erro** e o usuário clica *Concluir* (avisos
podem ficar: aparecem no card do bot).

### 4.4 UI (modal, HIG, bots)

- Entrada: no formulário do bot (`TeamWindow`), um botão **"Contrato…"** ao lado de "Draft with AI". No card,
  um chip "Contrato: 2 avisos" ou "Sem contrato". O command palette ganha `team.contract` ("AI: Bot Contract…").
- **Modal dispensável** (preferência do usuário: modal, não aba), `ModalPanel` como o `PlanReview`. Layout em
  duas colunas:
  - **Esquerda, "Perguntas"**: uma pergunta por vez, num card grande, com respostas sugeridas em botões (estilo
    sheet do macOS), campo de resposta, *Pular* e *Sugerir* (pede ao modelo). Abaixo, a lista compacta do que já
    foi respondido (clicável para refazer).
  - **Direita, "Contrato"**: segmented control `Formulário | TOML | Prévia (Claude Code)`. O formulário mostra os
    campos do esquema; o TOML é editável (o lint roda ao digitar, com debounce); a prévia mostra o `.md`
    compilado para a engine escolhida num popup.
  - **Rodapé**: lint resumido ("0 erros · 2 avisos", clicável), `Cancelar` à esquerda, `Salvar` e o primário
    `Salvar e publicar` à direita (HIG: primário à direita, Esc cancela, Return confirma).
- Estados: *Rascunho*, *Perguntando ao modelo…*, *Sem erros*, *Publicado (hash)*. Seguem o tema Cupertino
  claro/escuro padrão; nada de cor fora dos tokens do tema.
- Na UI tudo se chama "bot" (nunca "agente").

### 4.5 Multi-engine

O entrevistador é um bot built-in (`id = "sabatina"`, com o próprio contrato) e roda na engine escolhida no popup
do modal (padrão: a do Maestro). Como o protocolo é texto puro e o patch é aplicado pelo editor, funciona igual em
Claude Code, Codex, Antigravity, Kiro, OpenCode ou um ACP do usuário. Sem engine instalada, o banco determinístico
continua funcionando (só sem *Sugerir*).

---

## 5. Compilação por engine

`src/contract/contract_compile.{hpp,cpp}` (puro):

```cpp
struct Compiled {
    team::Teammate bot;          // id, name, description, tools, skills, model, engine, persona, instructions
    std::string body;            // o prompt completo (seções na ordem de 5.1)
    std::string capsule;         // a forma compacta (§7.2), <= 1500 chars
    std::vector<session::ApprovalRule> denies;  // os never enforce=deny (teammate = id)
    std::vector<std::string> unsupported;       // "maxTurns: not supported by Kiro, enforced by the editor"
    std::string hash;
};
Compiled compile(const Contract& c, std::string_view engine_id, const CompileEnv& env);
```

O corpo é montado por seções, sempre na mesma ordem (o compilado fica estável e diffável):

1. Quem é + `goal.statement` + `non_goals`
2. `## Inputs` (nome, tipo, obrigatório)
3. `## How you work` (`procedure` numerado)
4. `## Never` (cada `never.rule`, marcando as impostas pelo editor: "(the editor blocks this)")
5. `## Stop and ask` (`ask_when` → "end with `STATUS: BLOCKED - <prefix>: ...`" ou "use the odin `ask_user` tool")
6. `## Done when` (cada `check` + a evidência pedida)
7. `## Report (required format)`: as `output.sections` deste bot, no lugar do `report_contract` genérico
8. `## STATUS`: as palavras, `means`, `requires` e o formato exato da linha
9. `## Examples` (os bons; os ruins rotulados "do NOT answer like this")
10. `## Notes` (o `notes`)
11. Os sufixos que o Odin já põe hoje (`tone_instruction`, "Decision: …", notas de memória: `full_prompt`)

### 5.1 Mapeamento por engine

| Engine | Onde escreve (`engine::Setup`) | Frontmatter / estrutura | Imposto nativamente | Vira texto / imposto pelo editor |
|--------|-------------------------------|-------------------------|---------------------|----------------------------------|
| **Claude Code** | `project_bots_dir` = `<root>/.claude/agents/<id>.md`, ou `~/.claude/agents`; bots do editor via `claude --agents <json>` (`team::agents_json`) | `name`, `description`, `tools` (allowlist, de `tools.allow` + `mcp__*` de `tools.mcp`), `model`, `skills`; chaves do Odin (`odin-contract`, `mascot`...) que o Claude Code ignora (`teammate.hpp`). Se o CLI instalado suportar `disallowedTools`/`maxTurns`/`permissionMode` no frontmatter de subagente, usar; **verificar na doc oficial em M1 e decidir pela versão detectada** (`SetupStatus::version`) | tools allowlist, model | `never` (deny via approver do editor quando a sessão é do editor; senão só texto), scope, budget, status/relatório |
| **Codex** | não tem agentes próprios (`CodexSetup::caps`: sem `agents`/`publish`) | — | — | Persona **carregada** (`team::plan_persona` → `Carried`): o corpo inteiro no primeiro prompt. Exportação opcional "Copiar como seção de AGENTS.md" (o editor não edita arquivos de outra ferramenta; regra de `engine_setup.hpp`). `never`/scope pelo pedido de permissão do ACP (`session/request_permission`) respondido pelo approver |
| **Antigravity (agy)** | `published_agent` = `~/.gemini/config/agents/odin-<id>.md` | `name: odin-<id>`, `description` | — | corpo inteiro; tools por texto + permissão ACP |
| **Gemini CLI (legado)** | — | — | — | carregado |
| **Kiro** | `~/.kiro/agents/odin-<id>.json` ou `<root>/.kiro/agents` (`kiro::agent_json`) | `name`, `description`, `prompt`, `tools` (hoje `["*"]`: passa a receber a allowlist mapeada para os nomes do Kiro: `fs_read`, `fs_write`, `execute_bash`...), `allowedTools`, `includeMcpJson` | tools | resto no `prompt` |
| **OpenCode** | `~/.config/opencode/agent/odin-<id>.md` | `description`, `model`, `tools: {write: false, edit: false, bash: true}` (mapa bool), `permission` quando o `never` cabe no esquema dele (bash patterns) | tools, parte de `never` | resto no corpo |
| **ACP genérico** | — | — | — | carregado; enforcement só pelo editor (permissões ACP) |

Os mapas de nomes de ferramenta (`Bash` → `execute_bash` no Kiro, `bash` no OpenCode) ficam numa tabela em
`contract_compile.cpp`, testada. O que não tiver mapeamento vai para `Compiled::unsupported` e aparece na prévia
("Esta engine não impõe X: o editor impõe" ou "...: só texto").

### 5.2 Publicação

`Salvar e publicar` usa o caminho que já existe: `Setup::publish_agents` (Kiro, agy, OpenCode, via
`PublishedBot{bot, prompt}`), passando `Compiled::body` como `prompt`. Para Claude Code, os bots do editor seguem
por `agents_json` (sessões do editor); escrever um `.md` em `.claude/agents` (para uso fora do Odin) é uma ação
explícita do usuário, com escopo escolhido. Os dois carregam `odin-contract: <id>@<rev> <hash>`.

### 5.3 Importação e round-trip de `.md` existentes

`contract::import_markdown(text, engine_origin) -> ImportResult{Contract draft; std::vector<Issue> gaps;}`,
best-effort e puro:

- Frontmatter (`team::parse_markdown`): `name`/`description`/`tools`/`model`/`skills` → identidade, `tools.allow`,
  `[engine]`.
- Corpo, por heurística de linha:
  - Linhas com `never|nunca|do not|não (faça|use)` → `never[]` com `enforce = "prompt"`. Comandos entre crases
    nessas linhas viram `pattern` sugerido.
  - Listas numeradas → `procedure[]`.
  - `STATUS:` e palavras do vocabulário conhecido → `status.words[]` (as mesmas regras de `heuristic_profile`).
  - Títulos "Report", "Relatório", "Output" e seus itens → `output.sections[]`.
  - "if/when ... stop|ask|pare|pergunte" → `ask_when[]`.
  - Sufixos do Odin (tom, emoji, "Decision:", memória) são reconhecidos e **descartados** (o compilador os recoloca).
  - O resto vai para `notes`.
- Depois abre o grilling com os gaps. O original nunca é alterado (o import gera um contrato novo).
- Round-trip garantido só para o que o Odin compilou: `import_markdown(compile(c).body)` reconstrói `c` a menos de
  `notes`/`examples` (há teste de propriedade em `unit_contract.cpp`).

---

## 6. Enforcement em runtime

Sem contrato, **nada muda**: os caminhos atuais (`status_word`, `status_of`, `status_reminder`) continuam como
estão. Com contrato, o editor passa a validar e a devolver.

### 6.1 Validação do relatório

`src/contract/contract_enforce.{hpp,cpp}` (puro):

```cpp
struct ReportCheck {
    std::string word;              // normalizado (alias -> word); "" nenhum válido
    std::string kind;              // ok | warn | error
    std::string reason;            // o texto depois de " - "
    std::vector<std::string> problems;   // "missing section ## Findings", "STATUS word REVIEWED is not one of ..."
    bool ok() const { return problems.empty() && !word.empty(); }
};
ReportCheck check_report(const Contract& c, std::string_view report, const CheckEnv& env);
std::string bounce_message(const Contract& c, const ReportCheck& r, int attempt);
```

Regras de `check_report`:

1. **Status estrito** (`contract::parse_status`): só a **última linha não vazia fora de bloco de código e de
   citação (`>`)**, no formato de `status.line`. Isso corrige F3. Palavra fora do vocabulário do bot (com
   aliases) é problema (F1, F4, F5).
2. `requires` da palavra: `section:X` presente e não vazia (ou `none_ok`), `reason` não vazio (F8), `files` (a
   sessão editou algo: `conv.edited()`), `evidence:Y` (a seção de evidência do `done_when` Y existe).
3. `output.sections`: obrigatórias presentes, `shape`/`pattern` conferidos, `max_chars`. `format = json`: o
   objeto (via `first_object` de `workflow.cpp`) tem as chaves e os tipos.
4. `done_when` com `verify = command|file_exists|git`: o editor **roda a verificação** (comando no cwd do bot, com
   timeout, pelo mesmo runner de processos da sessão) só quando a palavra é `ok`. Uma falha vira o problema
   "done_when.tests-pass failed: exit 1 (last lines: ...)". (Rodar comando é opt-in por contrato:
   `verify = command` exige confirmação na primeira publicação, como uma regra de aprovação.)

`bounce_message` é preciso e curto, e cita os `id`s:

```
Your report was not accepted (attempt 1 of 2):
- STATUS word "REVIEWED" is not one of: APPROVED, CHANGES_REQUESTED, BLOCKED.
- Section "## Findings" is missing (required by CHANGES_REQUESTED).
Reply with the full report again in the required format. Do not redo the work.
```

### 6.2 Onde pluga

| Ponto | Hoje | Com contrato |
|-------|------|--------------|
| `flow_center.cpp:472` (passo de flow / delegação pelo `delegate`) | se falta STATUS: 1 `status_reminder` | `check_report`; se falha e `attempt < runtime.max_bounces` (padrão 2): `s.send(bounce_message)` na mesma sessão; senão `res.failed` com os problemas em `res.error` |
| `Orchestrator::step_done` (`orchestrator.cpp:1031`) | `word` cru, `status_kind(word, vocab_)` global | recebe o `word` **normalizado** e o `kind` do contrato do bot do passo; `Step::on`/`loop_until`/`max_rounds` ausentes herdam de `contract.on` |
| `flow::build_package` / `handoff_prompt` | `report_contract(vocab)` genérico (F7) | `Handoff` ganha `std::string contract_report`: as seções 7 e 8 do compilado substituem o genérico |
| `subagent_viewer.cpp:175/256` | `team::status_of(report, profile vocab)` | `contract::parse_status` quando o subagente tem contrato (por `match_agent`) |
| Subagente nativo do Claude Code (Agent tool do Maestro) | só observado (`apply_event`, hook `SubagentStop` do plugin em `claude_integration.cpp:287`) | o hook `SubagentStop` consulta o editor (endpoint já usado pelos hooks) e, se o relatório falha, responde `{"decision":"block","reason":<bounce_message>}` para o subagente continuar. **Verificar** o suporte exato a `decision: block` em `SubagentStop` na doc do Claude Code em M3; sem suporte, o editor injeta o bounce no Maestro ("o relatório de revi foi rejeitado: ...; devolva a ele") |
| `team::status_of` / `flow::status_word` | dois parsers (F2) | mantidos para quem não tem contrato; os dois passam a chamar `contract::parse_status` quando recebem um vocabulário `strict` |

### 6.3 `never` e scope

- **`never` com `enforce = deny`** vira `ApprovalRule{tool, spec = pattern, Decision::Deny, teammate = id}`
  **efêmera** (em memória, nunca gravada em `<config>/approval-rules.json` nem em `settings.local.json`). Ela é
  aplicada pelo approver do editor no `can_use_tool` (Claude Code) e no `session/request_permission` (ACP), antes
  das regras do usuário: um deny do contrato não pode ser desfeito por um allow genérico. A negação devolve ao
  modelo "Blocked by bot contract: never.no-force (Never force-push)".
- **Limite conhecido**: em `bypassPermissions` a engine não pergunta. O editor então (a) avisa no card do bot
  ("modo sem permissões: never não é imposto"), e (b) para Claude Code, se o plugin Odin estiver instalado, um hook
  `PreToolUse` pode negar (mesmo endpoint). Decisão em §11.
- **Scope**: `scope.write`/`forbid` viram denies de `Edit|Write|NotebookEdit(<glob>)` fora do permitido e de
  `Read|Grep|Glob(<forbid>)`. Reaproveita o mapeamento de ferramentas ACP → nomes de arquivo de
  `workspace/scope_reach` (item 3 do cabeçalho de `scope_reach.hpp`) e o approver que já nega fora do search scope.
  `scope.cwd = worktree` usa `flow/worktrees`.
- `Bash` escreve arquivo sem passar por `Edit`: o scope **não** cobre isso (honesto na UI). A cobertura parcial
  vem da verificação pós-turno: `conv.edited()` mais `git status` no cwd, e arquivos fora de `scope.write` viram
  problema no `check_report` ("wrote outside scope: ...").

### 6.4 Budget

- Por bot, por tarefa: `max_turns` (turnos contados na sessão do bot), `max_tokens`/`max_cost_usd` (os mesmos
  números do `Node`: `tokens`, `cost_usd`), `max_minutes` (`start`/`end`).
- Implementação: `contract::over_budget(const Budget&, usage)` no mesmo estilo de `flow::over_budget` (mensagem
  "budget exceeded: ..."). Checado a cada `on_turn_finished` e no timer de stall que o `FlowCenter` já tem. Ao
  estourar: interrompe a sessão (`AgentSession::interrupt`), sintetiza `STATUS: <on_exceeded> - budget: <motivo>`
  e segue a transição do contrato.
- O `Budget` de flow continua sendo o teto do flow; o do contrato é o teto do bot. Vale o menor.

### 6.5 Coerência com flows existentes

`flow::validate` ganha checagens quando o `Runner::teammate` do passo tem contrato:

- `loop_until`/`on.<W>` com W fora do vocabulário do bot: **erro** (hoje passaria e cairia em F1);
- `Step::max_rounds` maior que o do contrato: aviso;
- `{{steps.<id>.report}}` de um passo cujo bot tem `format = json`: info (o próximo recebe JSON).

Sem contrato, nenhuma checagem nova.

---

## 7. Resiliência à compactação

### 7.1 Detecção por engine

| Engine | Sinal | Onde |
|--------|-------|------|
| Claude Code | `system/compact_boundary` (com `trigger`, `pre_tokens`) | `agent_protocol.cpp:422` → `ContextUsage::compacted = true`, `take_compactions()` |
| Claude Code (plugin Odin instalado) | hook `SessionStart` com `source = "compact"` (já existe hook `SessionStart` em `claude_integration.cpp:285`; **verificar** o matcher `compact` na doc) e `PreCompact` | o hook pode devolver `additionalContext`, que entra no próprio contexto pós-compactação, antes da próxima chamada ao modelo |
| ACP (Codex, Kiro, agy, OpenCode) | sem evento padrão. Heurística: `context_usage.used` cai > 40% entre dois `usage_update` da mesma sessão, sem `session/new` | `acp_protocol.cpp:790` (já emite `context_usage`) → novo `Conversation::suspect_compaction()` |
| Todas | **canário** opcional: a cápsula pede `CONTRACT: <hash8>` antes do STATUS; sem ele, o `check_report` registra "contract lost?" e re-injeta | `contract_enforce` |
| Slash `/compact` digitado | `Passthrough` (`engine.hpp:49`) | marca a re-injeção para o próximo envio |

### 7.2 A cápsula (forma compacta)

Gerada por `compile()`, no máximo ~1500 caracteres, só com o que não pode se perder:

```
<odin-contract bot="gito" rev="1" hash="3f9a1c2e">
Goal: one commit with exactly the given files, pushed to the current branch's upstream.
Never: force-push · tags/releases · merge · push another branch · git add -A/. · change git config · edit code.
Stop with STATUS: BLOCKED - <reason>: identity missing · operation in progress · rebase conflict · push rejected · work not ready.
Report: ## Commit (<hash> <subject>) · ## Pushed to · ## Left unstaged (paths or "none").
Last line exactly: STATUS: READY | BLOCKED - <reason> | ERROR - <reason>
</odin-contract>
```

### 7.3 Onde re-injeta (o editor é dono da cópia)

- **Pós-compactação**: `AgentSession` ganha `contract_capsule_` e `capsule_due_`. Com `compacted`,
  `suspect_compaction` ou canário ausente, `capsule_due_ = true`; o próximo `send()` prefixa a cápsula (no mesmo
  ponto em que `carried_`/`<instructions>` são prefixados hoje, `agent_session.cpp:399-410`). Para Claude Code com
  plugin, o hook `SessionStart(compact)` entrega a cápsula **imediatamente** (sem esperar o próximo envio do
  usuário), o que importa em turnos longos e autônomos. `Injected` ganha o campo `contract` (o painel de uso mostra
  quanto custa).
- **Turno autônomo em andamento** (um passo de flow que compacta no meio): se o turno termina e `check_report`
  falha, o bounce já leva a cápsula junto.
- **Troca de engine** (`session/handoff.cpp handoff_prompt`, Mod+Alt+E): o handoff inclui a cápsula logo depois do
  resumo, embrulhada como o resto (`handoff_wrap`/`handoff_unwrap` a escondem na releitura).
- **Retomada** (`resume_picker`, `session_history` / `seed_handoff`): sessão retomada → `capsule_due_ = true` no
  primeiro envio, porque não dá para saber se a engine ainda tem a versão atual (o hash pode ter mudado desde então).
- **Context editor** (`handoff_from_selection`): a cápsula entra como nota fixada **não removível**, junto com
  `pinned_notes_section`.
- **Contrato mudou durante a sessão** (hash novo): cápsula marcada como "updated" no próximo envio.
- Flows: cada passo começa com `build_package`, que já é fresco; a cápsula entra também nos bounces e no
  `{{feedback}}` de loops longos.

---

## 8. Migração e compatibilidade

1. **Contratos são opcionais.** `StatusVocab`, `WorkflowProfile`, `flow::Vocabulary`, `report_contract`,
   `status_reminder`, os flows `.yml` e os bots `.md` seguem funcionando, byte a byte, sem contrato. Todo caminho
   novo começa com `if (const Contract* c = contracts.of(teammate_id))`.
2. **`Teammate` ganha um campo**: `std::string contract;` (caminho do `.bot.toml`, "" nenhum). `parse_markdown`
   lê `odin-contract:` do frontmatter para ligar um `.md` publicado ao contrato.
3. **Auto-derivação do CLAUDE.md** (`WorkflowProfile` → contratos rascunho), ação "Criar contratos a partir do meu
   workflow" na aba Workflow:
   - `profile.agents[]` → um contrato por agente (`role` → `goal.statement` rascunho), importando o `.md` do agente
     quando existir (§5.3);
   - `profile.vocab` → `status.words` (ok/warn/error), `strict = false` no rascunho (não quebra nada até o
     usuário revisar);
   - `stages[].loop_with` + `max_rounds` → `on.<warn>` com `send_to` = agente anterior do estágio, `max_rounds`;
   - `human_contact` → `ask_when` com `via = "ask_user"`;
   - `git.rules` → `never` no bot que comita (`git.who_commits`);
   - `artifacts` (ex.: `_painel/<T>-<agent>.md`) → `handoff` (o caminho vira nota; `verify = file_exists` sugerido).
   Tudo isso é rascunho, abre no grilling e nunca é publicado sem o usuário salvar.
4. **Maestro adaptativo**: `adaptive_maestro_prompt` continua dizendo que o CLAUDE.md manda. Quando os bots
   citados têm contrato, o roster (`maestro_section`) passa a incluir, por bot, a linha de status e as transições
   (2 linhas cada), e o editor passa a impor F9 pelos contratos.
5. **Feature flag**: `[ai] bot_contracts = true` (padrão `true` para ler e lintar; enforcement com
   `contract_enforce = "warn" | "bounce"`, padrão `bounce` só para contratos com `status.strict = true`).

---

## 9. Exemplo completo: gito (bot real do plugin do Odin)

Fonte: `~/.claude/plugins/cache/odin/odin/2.4.0-*/agents/gito.md` (o mesmo de `builtin_team()`). Não há
`~/.claude/agents` nem `~/.claude/CLAUDE.md` nesta máquina; o protocolo de status do usuário aparece de verdade no
skill `epic-dispatch` (`STATUS: READY` / `STATUS: BLOCKED - <motivo>`, com "sem essa linha o orquestrador marca
`falhou`"), que fecha o exemplo em 9.6.

### 9.1 Antes (resumo do prompt atual)

- Frontmatter: `name: gito`, `description` boa (o que faz, quando usar, o que nunca faz), `tools: Bash, Read, Grep, Glob`.
- Corpo: "única função: commitar e enviar"; 7 passos numerados (ler contexto git, stage só do que pertence, mensagem
  no estilo do repo, identidade, push com `pull --rebase`, sem tags/merge/force, relatório em 2-3 linhas).
- Sufixos do Odin: emoji/assinatura, tom, linha "Decision:", caminho do arquivo de memória.

### 9.2 Achados do lint no prompt atual (via `import_markdown` + lint)

| Código | Trecho | Achado |
|--------|--------|--------|
| BC150/BC151 | "Report in two or three lines" | Sem vocabulário de status. O Maestro (passo 6, "check the result against the expected output") só tem prosa para conferir. `status_word` devolve "" e, num flow, o passo falha "no STATUS line, even after a reminder". |
| BC160 | "if the work is not ready, say so and stop" | Saída de parada sem status: deveria ser `BLOCKED - not-ready`. |
| BC123 | "unless the user asked for it in this request" (×2: force-push; tags/merge/outra branch) | O gito, delegado, não vê o pedido do usuário. Vira `inputs.allow_force: bool` e `inputs.allow_tag: bool` + `unless_input`. |
| BC120 | "`git worktree list` when it matters" | Vago: quando? Sugestão: "when `git rev-parse --git-common-dir` ≠ `--git-dir`". |
| BC120 | "a short body that says why when it is not obvious" | Vago. Sugestão: "a body when the change touches > 3 files or the subject cannot say why". |
| BC122 | "about 72 characters" | Quantificador aproximado. Sugestão: "≤ 72 characters". |
| BC135 | "Never force-push", "never change git config", "never create tags" | Só em prosa com `Bash` liberado: nada impede. Viram `never` com `enforce = deny`. |
| BC132 | deny ingênuo `git config*` × passo 4 "use `git config user.name`" | Contradição detectada ao propor o deny: estreitar para escrita (`git config --global*`, `git config --unset*`, `git config user.* *`). |
| BC110 | (nenhum) | Sem `done_when` verificável. Proposta: HEAD novo só com os arquivos dados; branch não está à frente do upstream. |
| BC170/BC171 | (nenhum) | Sem budget (gito é curto: 15 turnos / 10 min). |
| BC102 | — | ok (descrição com "Use it whenever..."). |
| BC134 | "You do not edit code" | Info: `Edit`/`Write` já estão fora de `tools`; a regra fica como texto, sem deny. |

### 9.3 Perguntas do grilling (amostra, na ordem)

1. (BC150) "Quando o gito termina, que palavra ele deve escrever na última linha? Sugestões: `READY | BLOCKED | ERROR` (seu padrão no epic-dispatch)."
2. (BC160) "'Se o trabalho não estiver pronto, diga e pare': isso é `BLOCKED - not-ready`?"
3. (BC123) "Força no push só quando você pede. O Maestro passa isso como parâmetro `allow_force` (padrão não)?"
4. (BC110) "Como provar que terminou? Sugestão: `git show --name-only --format= HEAD` ⊆ arquivos recebidos **e** `git status --porcelain=v2 --branch` com `+0` à frente."
5. (BC132) "Proibir `git config*` bloqueia a leitura da identidade (passo 4). Estreitar para escrita?"
6. (BC154) "Quando `BLOCKED`, o motivo deve começar com qual prefixo? Sugestões: `identity | in-progress | conflict | rejected | not-ready`."
7. (BC170) "Teto por tarefa: 15 turnos e 10 minutos está bom?"

### 9.4 Depois: `gito.bot.toml`

```toml
schema   = "odin.bot/1"
id       = "gito"
name     = "Gito"
revision = 1
lang     = "en"
description = """Commits and pushes the work that is done: reads the git context (branch, upstream, status, diff, worktrees, \
the repository's commit style), stages only what belongs to the change, writes the commit message and pushes. Use it \
whenever changes must be committed or pushed. It never edits code, never tags, never releases."""

[goal]
statement = "Exactly one commit holding only the given files, pushed to the current branch's upstream."
non_goals = ["editing code", "fixing tests", "reviewing", "resolving conflicts", "tags and releases"]

[[inputs]]
name = "change"
type = "text"
required = true
description = "What changed and the intent of the commit message."
[[inputs]]
name = "files"
type = "paths"
required = true
description = "The files that belong to the change; everything else stays unstaged."
[[inputs]]
name = "allow_force"
type = "bool"
default = "false"
description = "The user explicitly asked for a force-push in this request."
[[inputs]]
name = "allow_tag"
type = "bool"
default = "false"
description = "The user explicitly asked for a tag, a merge or a push to another branch."

[[procedure]]
text = "Read `git status --porcelain=v2 --branch`, the upstream (ahead/behind) and whether a merge, rebase or cherry-pick is in progress."
tools = ["Bash"]
[[procedure]]
text = "Run `git worktree list` when `git rev-parse --git-common-dir` differs from `git rev-parse --git-dir`."
tools = ["Bash"]
[[procedure]]
text = "Stage only {{input.files}} by path. List every other change (someone else's edits, local config, build outputs, secrets) under Left unstaged."
tools = ["Bash"]
[[procedure]]
text = "Write the message in the style of `git log --oneline -15` (Conventional Commits, ticket prefix from the branch, language). Subject imperative, at most 72 characters; a body when the change touches more than 3 files or the subject cannot say why. Keep attribution lines the user or repository asks for."
tools = ["Bash"]
[[procedure]]
text = "Read the identity with `git config user.name` and `git config user.email`."
tools = ["Bash"]
[[procedure]]
text = "When behind: `git pull --rebase --autostash`, then `git push` (no upstream: `git push -u origin <branch>`)."
tools = ["Bash"]

[[done_when]]
id = "committed"
check = "HEAD is a new commit and its files are a subset of the given files"
verify = "command"
command = "git show --name-only --format= HEAD"
expect = "subset_of:input.files"
evidence = "Commit"
[[done_when]]
id = "pushed"
check = "the branch is not ahead of its upstream"
verify = "command"
command = "git status --porcelain=v2 --branch"
expect = "contains:# branch.ab +0"
evidence = "Pushed to"

[[never]]
id = "no-force"
rule = "Never force-push (no --force, no --force-with-lease)."
tool = "Bash"
pattern = "git push*--force*"
unless_input = "allow_force"
[[never]]
id = "no-tags"
rule = "Never create tags or releases, never merge, never push to another branch."
tool = "Bash"
pattern = "git tag*"
unless_input = "allow_tag"
[[never]]
id = "no-add-all"
rule = "Never stage everything blindly."
tool = "Bash"
pattern = "git add -A*|git add .|git add --all*"
[[never]]
id = "no-config-write"
rule = "Never change git config."
tool = "Bash"
pattern = "git config --global*|git config --unset*|git config user.* *"
[[never]]
id = "no-edit"
rule = "Never edit code."
enforce = "prompt"

[[ask_when]]
id = "identity"
when = "user.name or user.email is not set"
via = "status:BLOCKED"
reason_prefix = "identity"
[[ask_when]]
id = "in-progress"
when = "a merge, rebase or cherry-pick is in progress"
via = "status:BLOCKED"
reason_prefix = "in-progress"
[[ask_when]]
id = "conflict"
when = "the rebase conflicts or the push is rejected"
via = "status:BLOCKED"
reason_prefix = "conflict"
[[ask_when]]
id = "not-ready"
when = "the given files do not exist, have no changes, or the change is not finished"
via = "status:BLOCKED"
reason_prefix = "not-ready"

[tools]
allow = ["Bash", "Read", "Grep", "Glob"]
mcp = ["odin:remember"]

[scope]
cwd = "session"
read = ["**"]
write = []
forbid = [".env*", "**/*.pem", "**/id_*"]

[budget]
max_turns = 15
max_minutes = 10
on_exceeded = "ERROR"

[output]
format = "report"
max_chars = 1500
[[output.sections]]
name = "Commit"
shape = "line"
pattern = "^[0-9a-f]{7,40} .+"
[[output.sections]]
name = "Pushed to"
shape = "line"
[[output.sections]]
name = "Left unstaged"
shape = "paths"
none_ok = true

[status]
line = "STATUS: <WORD> - <reason>"
strict = true
[[status.words]]
word = "READY"
kind = "ok"
means = "committed and pushed"
requires = ["section:Commit", "section:Pushed to", "evidence:committed", "evidence:pushed"]
[[status.words]]
word = "BLOCKED"
kind = "warn"
means = "stopped on purpose: one of the ask_when cases"
requires = ["reason"]
[[status.words]]
word = "ERROR"
kind = "error"
means = "a command failed in a way not covered above"
requires = ["reason"]

[on.BLOCKED]
send_to = "caller"
[on.ERROR]
send_to = "stop"

[handoff]
format = "odin-report/1"
include = ["Commit", "Pushed to"]

[[examples]]
title = "normal push"
output = """🐸 Gito: ✅ shipped
## Commit
a1b2c3d fix(search): rg paths on Windows use backslashes
## Pushed to
origin/feat/engine-setup
## Left unstaged
none

STATUS: READY"""

[face]
emoji = "🐸"
mascot = "frog"
tone = "animated"

notes = "Keep the user's attribution lines exactly as the repository or the user's instructions give them."
```

O lint do contrato acima: `0 erros · 0 avisos · 1 info` (BC134, `no-edit` redundante com `tools.allow`).

### 9.5 Compilado para Claude Code (`.claude/agents/gito.md`)

```markdown
---
name: gito
description: "Commits and pushes the work that is done: reads the git context (branch, upstream, status, diff, worktrees, the repository's commit style), stages only what belongs to the change, writes the commit message and pushes. Use it whenever changes must be committed or pushed. It never edits code, never tags, never releases."
tools: Bash, Read, Grep, Glob, mcp__odin__remember
odin-contract: "gito@1 3f9a1c2e"
---
<!-- Generated by Odin from gito.bot.toml. Edit the contract, not this file. -->

You are Gito. Your goal: exactly one commit holding only the given files, pushed to the current branch's upstream.
Not your job: editing code, fixing tests, reviewing, resolving conflicts, tags and releases.

## Inputs
- change (text, required): what changed and the intent of the commit message.
- files (paths, required): the files that belong to the change; everything else stays unstaged.
- allow_force (bool, default false): the user explicitly asked for a force-push in this request.
- allow_tag (bool, default false): the user explicitly asked for a tag, a merge or a push to another branch.

## How you work
1. Read `git status --porcelain=v2 --branch`, the upstream (ahead/behind) and whether a merge, rebase or cherry-pick is in progress.
2. Run `git worktree list` when `git rev-parse --git-common-dir` differs from `git rev-parse --git-dir`.
3. Stage only the given files by path. List every other change under Left unstaged.
4. Write the message in the style of `git log --oneline -15` ... Subject imperative, at most 72 characters; ...
5. Read the identity with `git config user.name` and `git config user.email`.
6. When behind: `git pull --rebase --autostash`, then `git push` (no upstream: `git push -u origin <branch>`).

## Never
- Never force-push (no --force, no --force-with-lease), unless allow_force is true. (The editor blocks this.)
- Never create tags or releases, never merge, never push to another branch, unless allow_tag is true. (The editor blocks this.)
- Never stage everything blindly. (The editor blocks this.)
- Never change git config. (The editor blocks this.)
- Never edit code.

## Stop and ask
End your turn with `STATUS: BLOCKED - <reason>` when:
- identity: user.name or user.email is not set
- in-progress: a merge, rebase or cherry-pick is in progress
- conflict: the rebase conflicts or the push is rejected
- not-ready: the given files do not exist, have no changes, or the change is not finished

## Done when
- HEAD is a new commit and its files are a subset of the given files (prove it under ## Commit).
- The branch is not ahead of its upstream (prove it under ## Pushed to).

## Report (required format)
## Commit
<hash> <subject>
## Pushed to
<remote>/<branch>
## Left unstaged
one path per line, or "none"

## STATUS
The last line, exactly one of:
- `STATUS: READY`: committed and pushed (needs ## Commit and ## Pushed to)
- `STATUS: BLOCKED - <reason>`: stopped on purpose (one of the cases above)
- `STATUS: ERROR - <reason>`: a command failed in a way not covered above
The editor checks this report and sends it back if it does not follow this format.

## Example
(normal push, as in the contract)

## Notes
Keep the user's attribution lines exactly as the repository or the user's instructions give them.

You are 🐸 Gito (commit & push). Start every message you write with "🐸 Gito:".
(tone, "Decision:" and notes lines, as team::full_prompt adds today)
```

No Kiro, o mesmo corpo vai em `prompt`, com `tools` mapeado (`execute_bash`, `fs_read`). No Codex, o corpo vai
carregado no primeiro prompt e os quatro `never` com deny passam pelo `session/request_permission`.

### 9.6 Nota sobre o worker do `epic-dispatch` (implementador)

O template do skill já é quase um contrato: `## Status final` com `READY`/`BLOCKED - <motivo>` e "sem essa linha
o orquestrador marca falhou". No contrato, isso vira `status.strict = true`, `BLOCKED.requires = ["reason"]` com
`reason_prefix = "decisão"` para o caso de ADR, `done_when` "suíte BDD passa" (`verify = command` quando há runner,
senão `manual` com `evidence = "BDD"`) e `scope.cwd = worktree`. O ganho direto é F8: hoje o `- decisão: X` é
jogado fora pelos parsers; com contrato ele vira `ReportCheck::reason`, mostrado no card e roteável por prefixo.

---

## 10. Marcos

Tamanhos são estimativas de linhas novas/alteradas (C++ + testes), no estilo do repositório.

### M1: formato, lint e compilação (~3.000 LOC, 2 semanas)

- **Entregas**: parser TOML subconjunto; modelo `Contract` (load/save/canonical/hash); lint (todas as regras de
  §3 que não precisam de runtime); `compile()` para as 6 engines; prévia de texto; `.bot.toml` dos built-ins
  (Maestro, gito); CLI de teste `EDITOR_RUN contract:lint:<file>`.
- **Arquivos novos**: `src/core/toml_read.{hpp,cpp}`, `src/contract/contract.{hpp,cpp}` (modelo, I/O,
  precedência), `contract_lint.{hpp,cpp}`, `contract_compile.{hpp,cpp}`, `tests/unit_contract.cpp`.
- **Alterados**: `src/team/teammate.{hpp,cpp}` (`Teammate::contract`, `odin-contract` no frontmatter, `lint()`
  delega para o do contrato), `src/team/team.cpp` (carregar `<config>/bots` e `.odin/bots`),
  `src/engine/engine_setup.cpp` (`published_text` aceita o corpo compilado), `src/engine/kiro_model.cpp`
  (`agent_json` com a allowlist), `CMakeLists.txt`, `tests/CMakeLists.txt`.
- **Testes**: unitários do parser (casos de erro com linha); cada regra de lint com um caso positivo e um negativo;
  golden files de compilação por engine (`tests/golden/contract/gito.{claude.md,kiro.json,opencode.md}`); hash
  estável; precedência projeto > usuário > built-in.
- **Riscos**: o parser TOML virar um projeto à parte (mitigação: subconjunto documentado, erro claro); as chaves
  de frontmatter do Claude Code variarem por versão (mitigação: gate por versão e golden por versão).

### M2: grilling e UI no editor de bots (~2.500 LOC, 2 semanas)

- **Entregas**: banco de perguntas; protocolo `[ask]/[set]/[drop]`; `apply_patch` puro; o modal "Contrato…"
  (formulário, TOML, prévia, lint ao vivo); `import_markdown`; bot built-in `sabatina`; chips no card do TeamWindow.
- **Arquivos novos**: `src/contract/contract_grill.{hpp,cpp}` (puro), `contract_import.{hpp,cpp}` (puro),
  `src/team/contract_sheet.{hpp,cpp}` (o modal, `ModalPanel`), `ui/panels/contract_sheet.xml`.
- **Alterados**: `src/team/team_window.{hpp,cpp}` (botão, chip), `src/engine/engine_quick.cpp` (one-shot do
  entrevistador), `src/features/palette.cpp` / comandos (`team.contract`).
- **Testes**: `parse_grill_lines` (variações de formato, como os testes de `plan::parse_grill` em
  `tests/unit_plan.cpp`); `apply_patch` rejeita tipos errados; import do `gito.md` real (fixture copiada) gera os
  achados de §9.2; E2E com `tests/fakes/fake_claude.py` respondendo um roteiro `[ask]/[set]`
  (`EDITOR_RUN contract:grill`), seguindo o padrão `plan:<what>` de `PlanCenter::test`.
- **Riscos**: o modelo inventar comandos (mitigação: `[set]` sempre como sugestão, nunca automático; o lint roda
  depois); uma UI densa demais (mitigação: uma pergunta por vez, o resto colapsado).

### M3: enforcement em runtime e re-injeção (~2.800 LOC, 2-3 semanas)

- **Entregas**: `check_report` + `bounce_message` + `parse_status` estrito; integração em `flow_center`,
  `orchestrator`, `subagent_viewer`, `build_package`/`handoff_prompt`; denies efêmeros no approver; budget por bot;
  verificação de `done_when` por comando; detecção de compactação (Claude e heurística ACP); cápsula em
  `AgentSession` (pós-compactação, retomada, troca de engine, context editor); hook `SubagentStop`/`SessionStart`
  no plugin.
- **Arquivos novos**: `src/contract/contract_enforce.{hpp,cpp}`, `src/contract/contract_runtime.{hpp,cpp}` (cola
  com app: denies, budget, verificação por comando).
- **Alterados**: `src/flow/flow_center.cpp` (linhas ~440-490), `src/flow/orchestrator.cpp` (`step_done`,
  `use_branch`), `src/flow/flow_model.{hpp,cpp}` (`Handoff::contract_report`, `PackageInput`, `validate`),
  `src/session/agent_session.{hpp,cpp}` (cápsula, `Injected::contract`), `src/session/agent_protocol.{hpp,cpp}`
  (`suspect_compaction`), `src/engine/acp_protocol.cpp`, `src/session/approvals.cpp` / `approval_rules.cpp` (regras
  efêmeras por teammate), `src/session/handoff.cpp`, `src/session/subagent_viewer.cpp`,
  `src/panels/claude_integration.cpp` (hooks), `src/mcp/mcp_server.cpp` (endpoint consultado pelo hook).
- **Testes**: unitários de `check_report` (F1-F8, cada um com um caso); `parse_status` ignora código e citação;
  normalização de aliases; `over_budget` do contrato. E2E em `tests/unit_flows.cpp` com
  `tests/fakes/fake_flow_agent.py`: diretiva nova `[seq:k:REVIEWED,APPROVED]` → o primeiro relatório é devolvido com
  bounce e o segundo aceito; `[nosection:Findings]` → bounce; esgotar `max_bounces` → passo falha com os problemas.
  Compactação: `fake_claude.py` já responde `/compact` com `compact_boundary` → o envio seguinte contém
  `<odin-contract`; `fake_acp_agent.py` com queda de `usage_update` → idem. Deny: `fake_flow_agent.py --acp [perm]`
  pedindo `git push --force` → negado com a mensagem do contrato.
- **Riscos**: bounces aumentarem custo (mitigação: `max_bounces` 2 e bounce sem refazer o trabalho); falsos
  positivos da heurística ACP (mitigação: re-injetar custa ~400 tokens, então errar para o lado de re-injetar é
  aceitável); o comportamento de `decision: block` em `SubagentStop` (verificar; plano B descrito em §6.2); modo
  bypass sem enforcement (sinalizado na UI).

### M4: importação, migração e acabamento (~1.500 LOC, 1-2 semanas)

- **Entregas**: "Criar contratos a partir do meu workflow" (`WorkflowProfile` → rascunhos); importação em lote de
  `.claude/agents`, `.kiro/agents`, `.opencode/agent`; detecção de drift (`.md` editado à mão) com reimportar ou
  sobrescrever; roster do Maestro com linhas de contrato; histórico de revisões; documentação (`docs/bots.md` ou
  uma seção em `docs/flows.md`).
- **Alterados**: `src/team/workflow.{hpp,cpp}` (`contracts_from_profile`), `src/team/claude_config.cpp`
  (`maestro_section`), `src/team/team_window.cpp` (aba Workflow), `docs/flows.md`, `docs/features.md`.
- **Testes**: `contracts_from_profile` com o JSON de exemplo de `review_instructions` (planner/plan-reviewer,
  `max_rounds 5`) gera `on.CHANGES_REQUESTED{send_to=planner,max_rounds=5}`; import em lote não toca os
  originais (checagem de mtime e hash); drift detectado.
- **Riscos**: heurísticas de import fracas em prompts muito livres (mitigação: tudo que não for reconhecido vai
  para `notes`, e o grilling cobre os gaps).

---

## 11. Perguntas em aberto (só o dono decide)

1. **Parser**: subconjunto TOML próprio (consistente com `flow_yaml`) ou vendorizar o toml++? Ou aceitar também
   `.bot.yml` para reaproveitar `flow::parse_yaml`?
2. **Fonte da verdade**: quando o `.md` publicado for editado à mão, o padrão é reimportar para o contrato,
   sobrescrever o `.md` ou só avisar?
3. **Bounces**: limite padrão (2?) e se contam para `max_rounds` e budget.
4. **Canário** `CONTRACT: <hash>` nos relatórios: ligado por padrão (detecta perda em qualquer engine) ou só
   para ACP?
5. **Modo bypass**: sem perguntas de permissão, o `never` não é imposto. Bloquear a publicação/execução de bot
   com `never` deny nesse modo, ou só avisar?
6. **Idioma do prompt compilado**: sempre inglês (melhor aderência dos modelos) ou o `lang` do contrato?
7. **Aliases PT/EN**: `APROVADO` normaliza para `APPROVED` (um vocabulário) ou são palavras distintas com
   transições próprias?
8. **Open-core**: formato, lint e compilação são MIT; grilling com modelo e enforcement em runtime ficam no
   núcleo aberto ou entram no premium?
9. **Publicação no Claude Code**: os contratos de projeto devem gerar `.claude/agents/<id>.md` no repo
   automaticamente, ou só sob ação explícita?
10. **`verify = command`**: o editor pode rodar comandos de verificação sozinho (com confirmação na primeira vez),
    ou isso fica sempre manual?
