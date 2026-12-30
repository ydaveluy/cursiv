#include "cursiv/workspace/DefaultConfigurationProvider.hpp"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/parser/Parser.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ExecuteCommandHandler.hpp"
#include "cursiv/services/LspServices.hpp"
#include "cursiv/utils/FunctionRef.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/validation/ValidationCategory.hpp"
#include "cursiv/workspace/ConfigurationProvider.hpp"
#include "cursiv/workspace/DefaultDocumentFactory.hpp"
#include "cursiv/workspace/Document.hpp"
#include "support/RecordingClient.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"

namespace lsp = cursiv::lsp;
namespace {

using Names = std::vector<std::string>;

const std::string kRegister{lsp::RegistrationRequest::kMethod};
const std::string kFetch{lsp::ConfigurationRequest::kMethod};

// A section whose `state` is that text.
[[nodiscard]] cursiv::JsonValue section_with(std::string state) {
  cursiv::JsonValue::Object section;
  section["state"] = cursiv::JsonValue(std::move(state));
  return cursiv::JsonValue(std::move(section));
}

// A client that pulls `configuration` when told, and accepts the
// `didChangeConfiguration` registration unless told otherwise.
lsp::InitializeParams supporting(
    bool configuration, std::optional<bool> dynamicRegistration = true) {
  lsp::InitializeParams params;
  lsp::WorkspaceClientCapabilities workspace;
  workspace.configuration = configuration;
  if (dynamicRegistration.has_value())
    workspace.didChangeConfiguration.emplace().dynamicRegistration =
        *dynamicRegistration;
  params.capabilities.workspace = std::move(workspace);
  return params;
}

// A provider for the one language "workspace", and the client of its session.
struct World : support::LspWorkspace {
  support::RecordingClient client;
  cursiv::DefaultConfigurationProvider provider{shared};

  World() { shared.languageClient = &client; }

  void start(const lsp::InitializeParams& params = supporting(true)) {
    provider.initialize(params);
    provider.initialized();
  }
  // Answers the last fetch.
  void answer(std::string state) const {
    client.answer({section_with(std::move(state))});
  }
  // Sends a change of the settings, given as JSON.
  void change(std::string_view settings) {
    provider.updateConfiguration(
        {.settings = cursiv::JsonValue::parse(settings)});
  }
  // Sends a change that sets `state`.
  void push(const std::string& state) {
    change(R"({"workspace":{"state":")" + state + R"("}})");
  }
  // The `state` the provider holds.
  [[nodiscard]] std::optional<std::string> state() const {
    const auto value = provider.getConfiguration("workspace", "state");
    if (!value.has_value()) return std::nullopt;
    return value->string();
  }
};

// Subscribe first, fetch second; the section is readable once the answer
// arrives.
void the_pull_subscribes_before_it_fetches() {
  World world;
  world.start();
  CHECK(world.client.calls == (Names{kRegister, kFetch}));
  CHECK(world.client.asked == Names{"workspace"});
  CHECK(world.client.registered.size() == 1 &&
        world.client.registered[0]
                .registrations[0]
                .registerOptions->toJsonString() ==
            R"({"section":["workspace"]})");
  CHECK(!world.state().has_value());

  world.answer("pulled");
  CHECK(world.state() == "pulled");
}

// The pull follows `configuration` and the registration follows its own
// capability: a client that refuses dynamic registration, or never mentions
// it, is still asked for its settings but is never sent the registration.
void the_registration_follows_its_own_capability() {
  for (const std::optional<bool> dynamicRegistration :
       {std::optional<bool>{false}, std::optional<bool>{}}) {
    World world;
    world.start(supporting(true, dynamicRegistration));
    CHECK(world.client.calls == Names{kFetch});
    CHECK(world.client.asked == Names{"workspace"});
    world.answer("pulled");
    CHECK(world.state() == "pulled");
  }
}

// A client that does not support `configuration`, and no client at all.
void nothing_is_pulled_without_the_capability() {
  for (const bool dynamic : {false, true}) {
    World world;
    world.start(supporting(false, dynamic));
    CHECK(world.client.asked.empty());
    CHECK(world.client.calls == (dynamic ? Names{kRegister} : Names{}));
    world.push("pushed");
    CHECK(world.state() == "pushed");
  }

  World sessionless;
  sessionless.shared.languageClient = nullptr;
  sessionless.start();
  sessionless.change("null");
  CHECK(!sessionless.state().has_value());
}

void a_short_answer_is_clamped() {
  World world;
  world.start();
  world.client.answer({});  // the client answered nothing at all
  CHECK(!world.state().has_value());
}

void empty_changes_pull_fresh_configuration() {
  for (const std::string_view settings : {"null", "{}"}) {
    World world;
    world.start();
    world.answer("initial");

    world.change(settings);
    CHECK(world.client.calls == (Names{kRegister, kFetch, kFetch}));
    CHECK(world.state() == "initial");

    world.answer("refreshed");
    CHECK(world.state() == "refreshed");

    world.change(settings);
    world.client.answer({cursiv::JsonValue(nullptr)});
    CHECK(!world.state().has_value());
  }
}

// A change pulls the sections it leaves out, such as one the user removed, and
// the answer to an earlier pull is dropped.
void a_change_pulls_the_sections_it_leaves_out() {
  World world;
  (void)support::add_language<cursiv::LspServices>(
      world.shared, {"other", {".other"}, {}},
      support::create_workspace_parser(),
      support::create_workspace_reflection());
  const auto other = [&] {
    return world.provider.getConfiguration("other", "state");
  };
  world.start();
  CHECK(world.client.asked == (Names{"workspace", "other"}));
  const auto late = world.client.answer;
  world.push("pushed");
  CHECK(world.client.asked == Names{"other"});
  late({section_with("old"), section_with("old")});
  CHECK(world.state() == "pushed" && !other().has_value());
  world.answer("pulled");
  CHECK(other() == cursiv::JsonValue(std::string("pulled")));

  world.change(R"({"other":{"state":"kept"}})");
  CHECK(world.client.asked == Names{"workspace"});
  CHECK(world.state() == "pushed");
  world.client.answer({cursiv::JsonValue(nullptr)});
  CHECK(!world.state().has_value());
  CHECK(other() == cursiv::JsonValue(std::string("kept")));

  const std::size_t calls = world.client.calls.size();
  world.change(R"({"workspace":{},"other":{}})");
  CHECK(world.client.calls.size() == calls);
}

void readers_can_observe_configuration_updates() {
  World world;
  const std::string first(512, 'a');
  const std::string second(512, 'b');
  world.push(first);
  std::barrier start(2);
  std::atomic<bool> coherent{true};
  std::jthread reader([&] {
    start.arrive_and_wait();
    for (int i = 0; i < 1000; ++i) {
      const auto state = world.state();
      if (state != first && state != second) coherent = false;
    }
  });
  start.arrive_and_wait();
  for (int i = 0; i < 1000; ++i) world.push(i % 2 == 0 ? first : second);
  reader.join();
  CHECK(coherent);
}

void a_listener_can_read_the_updated_configuration() {
  World world;
  bool called = false;
  const auto listening = world.provider.onConfigurationSectionUpdate(
      [&](std::string_view section, const cursiv::JsonValue&) {
        called = true;
        CHECK(section == "workspace" && world.state() == "changed");
      });
  world.push("changed");
  CHECK(called);
}

// A change replaces the section whole; a non-object `settings` changes
// nothing; a name the section lacks, or a section that is no object, answers
// nothing.
void a_change_replaces_the_section_whole() {
  World world;
  world.change(R"({"workspace":{"old":"v0"}})");
  world.push("v1");
  CHECK(world.state() == "v1");
  CHECK(!world.provider.getConfiguration("workspace", "old").has_value());

  world.change("null");
  CHECK(world.state() == "v1");

  world.change(R"({"workspace":"v2"})");
  CHECK(!world.state().has_value());
}

// Every value received is told, the same as before included, until the
// subscription goes.
void pulled_and_pushed_values_reach_the_listeners() {
  World world;
  Names sections;
  auto listening = world.provider.onConfigurationSectionUpdate(
      [&](std::string_view section, const cursiv::JsonValue&) {
        sections.emplace_back(section);
      });
  world.start();
  world.answer("pulled");
  CHECK(world.state() == "pulled");
  CHECK(sections == Names{"workspace"});
  world.push("changed");
  world.push("changed");
  CHECK(sections == Names(3, "workspace"));

  listening.reset();
  world.push("unheard");
  CHECK(sections.size() == 3);
}

// Every section is told to every listener, even one after a failure; the first
// failure is reported last.
void a_failing_listener_does_not_hide_a_value() {
  World world;
  int failures = 0;
  Names sections;
  const auto failing = world.provider.onConfigurationSectionUpdate(
      [&](std::string_view, const cursiv::JsonValue&) {
        throw std::runtime_error("failure " + std::to_string(++failures));
      });
  const auto after = world.provider.onConfigurationSectionUpdate(
      [&](std::string_view section, const cursiv::JsonValue&) {
        sections.emplace_back(section);
      });
  std::string reported;
  try {
    world.change(R"({"workspace":{"state":"changed"},"other":1})");
  } catch (const std::runtime_error& failure) {
    reported = failure.what();
  }
  CHECK(reported == "failure 1" && failures == 2);
  CHECK(std::ranges::is_permutation(sections, Names{"workspace", "other"}));
  CHECK(world.state() == "changed");
}

// The typed view: both spellings, built-ins and registry names resolved by
// identity, unknown names dropped, duplicates folded, garbage empty.
void validation_categories_reads_both_spellings() {
  const support::CoreWorkspace world;
  const auto parse = [&](std::string_view json) {
    return cursiv::detail::validation_categories(cursiv::JsonValue::parse(json),
                                                 *world.ws->validationRegistry);
  };
  using Categories = std::vector<const cursiv::ValidationCategory*>;
  CHECK(parse(R"(["fast", "slow", "fast"])") ==
        (Categories{&cursiv::kFast, &cursiv::kSlow}));
  CHECK(parse(R"({"categories": ["built-in"]})") ==
        Categories{&cursiv::kBuiltIn});
  CHECK(parse(R"(["no-such-category"])").empty());
  CHECK(parse(R"({"other": 1})").empty());
  CHECK(parse(R"("not a list")").empty());
}

}  // namespace

int main() {
  cursiv::test::countExpectations();
  the_pull_subscribes_before_it_fetches();
  the_registration_follows_its_own_capability();
  nothing_is_pulled_without_the_capability();
  a_short_answer_is_clamped();
  empty_changes_pull_fresh_configuration();
  a_change_pulls_the_sections_it_leaves_out();
  readers_can_observe_configuration_updates();
  a_listener_can_read_the_updated_configuration();
  a_change_replaces_the_section_whole();
  pulled_and_pushed_values_reach_the_listeners();
  a_failing_listener_does_not_hide_a_value();
  validation_categories_reads_both_spellings();
  return cursiv::test::report("DefaultConfigurationProvider_test");
}
