// What may leave the machine (logs, crash reports, Sentry events) without saying who the user is
// or what they hold: the home folder becomes "~" (the user's own and any /Users/<name>,
// /home/<name>, C:\Users\<name>), e-mail addresses become "<email>", tokens and secrets are cut
// to their prefix ("glpat-[redacted]", "Bearer [redacted]", "password=[redacted]"). Pure text,
// no regex: cheap enough for every log line.
#pragma once

#include <string>
#include <string_view>

namespace ed::scrub {

// the home folder replaced by "~" (default: files::home() as set by set_home; empty: only the
// generic /Users/<name>, /home/<name>, C:\Users\<name> forms)
std::string paths(std::string_view text, std::string_view home = {});
// e-mail addresses, tokens (GitLab glpat- / gldt-, GitHub ghp_ / gho_ / ghu_ / ghs_ / ghr_ /
// github_pat_, Anthropic sk-ant-, OpenAI sk-, Slack xox?-, AWS AKIA, Google AIza, JWTs),
// "Bearer x", "token=x" / "password: x" / "api_key=x"
std::string secrets(std::string_view text);
// both
std::string all(std::string_view text, std::string_view home = {});
// the home the calls without one use (set once at startup, from files::home())
void set_home(std::string home);
// another spelling of it (its real path when the home is behind a symlink)
void add_home_alias(std::string alias);
const std::string& home();

} // namespace ed::scrub
