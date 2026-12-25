// A language client that keeps what the server sends it.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/protocol/Messages.hpp"
#include "cursiv/protocol/Types.hpp"
#include "cursiv/runtime/LanguageClient.hpp"
#include "cursiv/utils/JsonValue.hpp"
#include "cursiv/utils/JsonWriter.hpp"

namespace support {

class RecordingClient final : public cursiv::LanguageClient {
 public:
  // Each message but the diagnostics, by its method.
  std::vector<std::string> calls;
  std::vector<cursiv::lsp::PublishDiagnosticsParams> published;
  std::vector<cursiv::lsp::RegistrationParams> registered;
  std::vector<cursiv::lsp::ShowMessageParams> shown;
  // The sections of the last request for the settings, and what answers it.
  std::vector<std::string> asked;
  std::function<void(cursiv::JsonValue::Array)> answer;

  // Whether `uri` is published before the deadline, during a build.
  [[nodiscard]] bool awaitPublication(std::string_view uri) {
    std::unique_lock lock(_mutex);
    return _told.wait_for(lock, std::chrono::seconds(2), [&] {
      for (const auto& params : published)
        if (params.uri == uri) return true;
      return false;
    });
  }

 private:
  // Called from several workers at once; read back once the write is over.
  void send(std::string_view method, WriteParams params, Reply then) override {
    namespace lsp = cursiv::lsp;
    cursiv::detail::JsonWriter writer;
    const auto object = writer.begin();
    params(writer);
    writer.endObject(object);
    auto message = cursiv::JsonValue::parse(writer.text());
    const auto keep = [&](auto& all) {
      lsp::readJson(std::move(message.object().at("params")),
                    all.emplace_back());
    };

    const std::scoped_lock lock(_mutex);
    if (method == lsp::PublishDiagnosticsNotification::kMethod) {
      keep(published);
      _told.notify_all();
      return;
    }
    calls.emplace_back(method);
    if (method == lsp::RegistrationRequest::kMethod) keep(registered);
    if (method == lsp::ShowMessageNotification::kMethod) keep(shown);
    if (method == lsp::ConfigurationRequest::kMethod) {
      std::vector<lsp::ConfigurationParams> request;
      keep(request);
      asked.clear();
      for (const lsp::ConfigurationItem& item : request.front().items)
        asked.push_back(item.section.value());
      answer = [then = std::move(then)](cursiv::JsonValue::Array values) {
        then(std::move(values));
      };
    }
  }

  std::mutex _mutex;
  std::condition_variable _told;
};

}  // namespace support
