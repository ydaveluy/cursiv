#pragma once

namespace cursiv {

class ByteStream;
struct SharedLspServices;

// Runs one session on an open stream: 0 if the client asked for `shutdown`
// before `exit`, else 1. `shared` must hold its server and languages, and
// serves one session only: its services keep what the session told them.
[[nodiscard]] int startLanguageServer(SharedLspServices& shared,
                                      ByteStream& stream);

}  // namespace cursiv
