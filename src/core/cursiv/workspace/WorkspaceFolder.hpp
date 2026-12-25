#pragma once

#include <string>

namespace cursiv {

// A root an editor opened, and what it is called there.
struct WorkspaceFolder {
  std::string uri;
  // What the editor shows for it. Empty when the caller had no name to give --
  // a command line scanning a path -- and nothing reads it but a message.
  std::string name;
};

}  // namespace cursiv
