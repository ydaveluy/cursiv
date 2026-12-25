#pragma once

#include "cursiv/workspace/DocumentState.hpp"

namespace cursiv {

struct Document;

// What a build tells the workspace lock, for as long as `runBuild` runs it.
// That of an isolated build says nothing to anyone.
class BuildProgress {
 public:
  // Lets the reads in, on the thread of the write: from here to its end, no
  // document loses its text, its tree or its links.
  virtual void allowReads() = 0;
  // The build is done with this state for the whole workspace: its listeners
  // read at it, then `publishState` lets everyone.
  virtual void reachState(DocumentState) = 0;
  virtual void publishState(DocumentState) = 0;
  // The state of this document rose, or its build failed. From any thread.
  virtual void notifyDocument(const Document&) = 0;

 protected:
  ~BuildProgress() = default;
};

}  // namespace cursiv
