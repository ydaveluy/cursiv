// The store of a workspace's managed documents. Two spellings of one file
// are one id and one document, and an id outlives the document it named.

#include "cursiv/workspace/DefaultDocuments.hpp"

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cursiv/Check.hpp"
#include "cursiv/services/CoreServices.hpp"
#include "cursiv/services/ServiceRegistry.hpp"
#include "cursiv/services/SharedCoreServices.hpp"
#include "cursiv/utils/UriUtils.hpp"
#include "cursiv/validation/ValidationAcceptor.hpp"
#include "cursiv/validation/ValidationRegistry.hpp"
#include "cursiv/workspace/DefaultDocumentBuilder.hpp"
#include "cursiv/workspace/Document.hpp"
#include "cursiv/workspace/Documents.hpp"
#include "cursiv/workspace/MemoryFileSystemProvider.hpp"
#include "cursiv/workspace/TextDocument.hpp"
#include "support/Throws.hpp"
#include "support/WorkspaceWorld.hpp"
#include "support/World.hpp"
namespace {

using support::install;

// A complete container behind a store of its own: the tests below exercise
// the store alone, and every service it reaches is installed, as the registry
// requires of any container a service is reached through.
cursiv::SharedCoreServices& completeShared() {
  static support::World<> world;
  return world.shared;
}

std::shared_ptr<cursiv::Document> document(std::string uri) {
  return std::make_shared<cursiv::Document>(
      cursiv::TextDocument::create(std::move(uri), "t", 1, "abc"));
}

// The held document comes back without the factory being reached for, which
// keeps the common case cheap: a reference naming a file already open.
void get_or_create_returns_the_held_document() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("file:///a/b.t");
  store.addDocument(d);

  CHECK(store.getOrCreateDocument("file:///a/b.t", cursiv::kNoCancel) == d);
}

void a_document_is_found_by_uri_and_by_id() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("file:///a/b.t");
  store.addDocument(d);

  CHECK(store.hasDocument("file:///a/b.t"));
  CHECK(store.getDocument("file:///a/b.t") == d);
  CHECK(store.getDocument(d->id) == d);
  CHECK(store.getDocumentUri(d->id) == "file:///a/b.t");
  CHECK(store.all().size() == 1);

  CHECK(!store.hasDocument("file:///a/other.t"));
  CHECK(store.getDocument("file:///a/other.t") == nullptr);
  CHECK(store.getDocumentId("file:///a/other.t") == cursiv::kNoDocument);
  CHECK(store.getDocument(cursiv::kNoDocument) == nullptr);
}

// The store normalizes at every gate, or one file would be two documents.
void one_file_is_one_id_however_it_is_spelled() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("file:///a/b.t");
  store.addDocument(d);

  CHECK(store.getDocument("FILE:/a/b.t") == d);
  CHECK(store.getDocumentId("file:///a/b%2Et") == d->id);
  CHECK(store.getOrCreateDocumentId("file:///a/b.t") == d->id);
  CHECK(store.all().size() == 1);
}

// A scheme has no case, whatever it names: the store's gates and
// `containsUri` agree that both spellings are one document.
void one_scheme_is_one_id_whatever_its_case() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("MEM:///w/a.t");
  store.addDocument(d);

  CHECK(cursiv::containsUri("mem:///w", d->uri));
  CHECK(store.getDocument("mem:///w/a.t") == d);
  CHECK(store.getDocuments("mem:///w").size() == 1);
  CHECK(store.getDocuments("MEM:///w").size() == 1);
  CHECK(store.getOrCreateDocumentId("mem:///w/a.t") == d->id);
  CHECK(support::throws<cursiv::DocumentStoreError>(
      [&] { store.addDocument(document("mem:///w/a.t")); }));
  CHECK(store.all().size() == 1);
}

// A final slash names the same document: one id, and a second document under
// it is refused.
void a_final_slash_is_one_id() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto d = document("mem:///w/a.t");
  store.addDocument(d);

  CHECK(store.getOrCreateDocumentId("mem:///w/a.t/") == d->id);
  CHECK(store.getDocument("mem:///w/a.t/") == d);
  CHECK(support::throws<cursiv::DocumentStoreError>(
      [&] { store.addDocument(document("mem:///w/a.t/")); }));
  CHECK(store.all().size() == 1);
  CHECK(store.getDocuments("mem:///w").size() == 1);
}

// An id can exist before a document does, and still after it is gone: a
// description that outlives its document must stay nameable.
void an_id_outlives_its_document() {
  cursiv::DefaultDocuments store{completeShared()};
  const cursiv::DocumentId named = store.getOrCreateDocumentId("file:///a/b.t");
  CHECK(named != cursiv::kNoDocument);
  CHECK(store.getDocument(named) == nullptr);
  CHECK(!store.hasDocument("file:///a/b.t"));
  CHECK(store.getDocumentUri(named) == "file:///a/b.t");

  // The document gets the id its URI already had.
  const auto d = document("file:///a/b.t");
  store.addDocument(d);
  CHECK(d->id == named);

  const auto removed = store.deleteDocument("file:///a/b.t");
  CHECK(removed == d);
  CHECK(!store.hasDocument("file:///a/b.t"));
  CHECK(store.all().empty());
  // The id still names its URI, and a re-add gets it again.
  CHECK(store.getDocumentUri(named) == "file:///a/b.t");
  CHECK(store.getDocumentId("file:///a/b.t") == named);
  store.addDocument(document("file:///a/b.t"));
  CHECK(store.getDocument(named)->id == named);
}

// The caller holds what it removed: a reader mid-flight is not left dangling.
void a_removed_document_stays_alive_for_its_holder() {
  cursiv::DefaultDocuments store{completeShared()};
  store.addDocument(document("file:///a/b.t"));
  const auto held = store.deleteDocument("file:///a/b.t");
  CHECK(held != nullptr);
  CHECK(held->textDocument().getText() == "abc");
  CHECK(store.deleteDocument("file:///a/b.t") == nullptr);
  CHECK(store.deleteDocument(cursiv::kNoDocument) == nullptr);
}

void ids_are_never_reused() {
  cursiv::DefaultDocuments store{completeShared()};
  const cursiv::DocumentId first = store.getOrCreateDocumentId("file:///a/1.t");
  const cursiv::DocumentId second =
      store.getOrCreateDocumentId("file:///a/2.t");
  CHECK(first != second);
  (void)store.deleteDocument(first);
  CHECK(store.getOrCreateDocumentId("file:///a/3.t") != first);
  CHECK(store.getDocumentUri(first) == "file:///a/1.t");
}

// Refused, for the reason `deleteDocument` states: a silent replacement
// destroys the document while the index rows describing it stand.
void one_uri_is_added_once() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto held = document("file:///a/b.t");
  store.addDocument(held);
  CHECK(support::throws<cursiv::DocumentStoreError>(
      [&] { store.addDocument(document("file:///a/b.t")); }));
  CHECK(store.getDocument("file:///a/b.t") == held);
}

// The branch that reaches for the factory: a URI nobody holds is read, built
// into a document, and held from then on -- one read, not two.
void get_or_create_reads_the_disk_when_nothing_is_held() {
  support::CoreWorkspace world;
  install<cursiv::MemoryFileSystemProvider>(world.shared.fileSystemProvider)
      .addFile("file:///w/a.ws", "datatype A\n");
  auto& store = *world.shared.documents;

  const auto created =
      store.getOrCreateDocument("file:///w/a.ws", cursiv::kNoCancel);
  CHECK(created != nullptr);
  CHECK(created->textDocument().getText() == "datatype A\n");
  CHECK(store.getOrCreateDocument("file:///w/a.ws", cursiv::kNoCancel) ==
        created);

  // ...and `createDocument` builds from the text it is handed, no disk at all.
  const auto typed =
      store.createDocument("file:///w/b.ws", "datatype B\n", cursiv::kNoCancel);
  CHECK(typed != nullptr);
  CHECK(typed->textDocument().getText() == "datatype B\n");
  CHECK(store.getDocument("file:///w/b.ws") == typed);
}

// A folder is a prefix: its documents come back together, in URI order, until
// they are deleted.
void a_folder_answers_its_documents() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto y = document("file:///w/a/y.t");
  const auto x = document("file:///w/a/d/x.t");
  const auto own = document("file:///w/a");
  // Names that only start like the folder's are not under it.
  const auto dashed = document("file:///w/a-b/q.t");
  const auto longer = document("file:///w/ab/q.t");
  for (const auto& d : {y, longer, x, own, dashed}) store.addDocument(d);

  CHECK(store.getDocuments("file:///w/a") == std::vector{own, x, y});
  CHECK(store.getDocuments("file:///w/a/") == std::vector{own, x, y});
  CHECK(store.getDocuments("file:///w/a/y.t") == std::vector{y});
  CHECK(store.getDocuments("file:///w").size() == 5);
  CHECK(store.getDocuments("").empty());

  for (const auto& d : {own, x, y}) CHECK(store.deleteDocument(d->uri) == d);
  CHECK(store.getDocuments("file:///w/a").empty());
  CHECK(store.getDocuments("file:///w") == std::vector{dashed, longer});

  // As in `containsUri`, a query or a fragment is no part of the folder.
  const auto page = document("http://host/w?query");
  const auto under = document("http://host/w/a.t");
  for (const auto& d : {page, under}) store.addDocument(d);
  CHECK(store.getDocuments("http://host/w?query") == std::vector{page, under});
  CHECK(store.getDocuments("http://host/w/#part") == std::vector{under});
}

// Listing the store and asking for a folder stay cheap after many URIs came and
// went; `all` lists the documents in the order their ids were made.
void a_listing_stays_cheap_after_many_deletions() {
  cursiv::DefaultDocuments store{completeShared()};
  const auto first = document("file:///w/first.t");
  store.addDocument(first);
  for (int i = 0; i < 40'000; ++i) {
    const std::string uri = "file:///w/gone/" + std::to_string(i) + ".t";
    store.addDocument(document(uri));
    CHECK(store.deleteDocument(uri) != nullptr);
  }
  (void)store.getOrCreateDocumentId("file:///w/gone/named.t");
  const auto last = document("file:///w/last.t");
  store.addDocument(last);
  const auto back = document("file:///w/gone/7.t");
  store.addDocument(back);
  // A document at the folder's own URI leaves alone what is under it.
  store.addDocument(document("file:///w/gone"));
  CHECK(store.deleteDocument("file:///w/gone") != nullptr);

  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < 500; ++i) {
    CHECK(store.all() == std::vector{first, back, last});
    CHECK(store.getDocuments("file:///w/gone") == std::vector{back});
  }
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));

  CHECK(store.deleteDocument(back->uri) == back);
  CHECK(store.all() == std::vector{first, last});
  CHECK(store.getDocumentUri(back->id) == "file:///w/gone/7.t");
}

}  // namespace

int main() {
  a_document_is_found_by_uri_and_by_id();
  get_or_create_returns_the_held_document();
  one_file_is_one_id_however_it_is_spelled();
  one_scheme_is_one_id_whatever_its_case();
  a_final_slash_is_one_id();
  an_id_outlives_its_document();
  a_removed_document_stays_alive_for_its_holder();
  ids_are_never_reused();
  one_uri_is_added_once();
  get_or_create_reads_the_disk_when_nothing_is_held();
  a_folder_answers_its_documents();
  a_listing_stays_cheap_after_many_deletions();
  return cursiv::test::report("DefaultDocuments_test");
}
