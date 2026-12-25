#pragma once

#include <cstdint>

namespace cursiv::lsp {

enum class Sender : std::uint8_t { Client, Server, Both };

// The messages of the protocol, by who sends them. Only a request has a result.

template <class M>
concept ClientMessage = M::kSender != Sender::Server;
template <class M>
concept ServerMessage = M::kSender != Sender::Client;
template <class M>
concept Request = requires { typename M::Result; };

template <class M>
concept ClientRequest = ClientMessage<M> && Request<M>;
template <class M>
concept ClientNotification = ClientMessage<M> && !Request<M>;
template <class M>
concept ServerRequest = ServerMessage<M> && Request<M>;
template <class M>
concept ServerNotification = ServerMessage<M> && !Request<M>;

template <class M>
concept HasParams = requires { typename M::Params; };

}  // namespace cursiv::lsp
