// Fabric Evolution — every request on a connection gets its answer.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include "fabric/evolution/transport.hpp"
#include "support/test_harness.hpp"

namespace fabric::evolution {
namespace {

RpcResponse echo(const RpcRequest& request, const RequestContext&) {
  RpcResponse response;
  response.id = request.id;
  response.op = request.op;
  if (request.op == "large") {
    response.body = Json::object({{"text", Json(std::string(2U * 1024U * 1024U, 'x'))}});
  }
  return response;
}

}  // namespace

FABRIC_TEST(transport, requests_sent_together_are_all_answered) {
  FabricServer server(ServerOptions{}, echo);
  FABRIC_CHECK_OK(server.start());
  std::string together;
  for (const char* id : {"first", "second", "third"}) {
    const auto frame =
        encode_frame(Json::object({{"id", Json(id)}, {"op", Json("echo")}}).dump(), 0, FrameLimits{});
    FABRIC_CHECK_OK(frame);
    together += frame.value();
  }
  const auto peer = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(server.port());
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  FABRIC_CHECK(::connect(peer, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
  TcpConnection connection(static_cast<SocketHandle>(peer), FrameLimits{}, "server");
  connection.set_io_deadline_ms(3000);
#if defined(_WIN32)
  (void)::send(peer, together.data(), static_cast<int>(together.size()), 0);
#else
  (void)::send(peer, together.data(), together.size(), 0);
#endif
  for (const char* id : {"first", "second", "third"}) {
    const auto frame = connection.receive_frame();
    FABRIC_CHECK_OK(frame);
    const JsonParseResult parsed = parse_json(frame.value().payload);
    FABRIC_CHECK(parsed.ok());
    FABRIC_CHECK_EQ(json_string_or(*parsed.value, "id", ""), std::string(id));
  }
}

FABRIC_TEST(transport, an_answer_that_does_not_fit_is_refused_in_words) {
  FabricServer server(ServerOptions{}, echo);
  FABRIC_CHECK_OK(server.start());
  RpcRequest request;
  request.id = "1";
  request.op = "large";
  const auto response = rpc_call("127.0.0.1", server.port(), request, ServerOptions{});
  FABRIC_CHECK_OK(response);
  FABRIC_CHECK_ERR(response.value().status, ErrorCode::BoundsExceeded);
}

}  // namespace fabric::evolution
