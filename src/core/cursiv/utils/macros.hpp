#pragma once
// Every compiler builtin, attribute and intrinsic the tree uses is named
// here and nowhere else, and each but CURSIV_MUSTTAIL has a fallback.

#if defined(__has_builtin)
#define CURSIV_HAS_BUILTIN(x) __has_builtin(x)
#else
#define CURSIV_HAS_BUILTIN(x) 0
#endif

// A whole pack deduplicated in one expansion, first occurrence kept, in
// order. Without the builtin, typelist folds the pack;
// `-DCURSIV_HAS_DEDUP_PACK=0` forces that fold.
#ifndef CURSIV_HAS_DEDUP_PACK
#if CURSIV_HAS_BUILTIN(__builtin_dedup_pack)
#define CURSIV_HAS_DEDUP_PACK 1
#else
#define CURSIV_HAS_DEDUP_PACK 0
#endif
#endif
#if CURSIV_HAS_DEDUP_PACK && !defined(CURSIV_DEDUP_PACK)
#define CURSIV_DEDUP_PACK(...) __builtin_dedup_pack<__VA_ARGS__>
#endif

// Compare the types directly where the compiler can avoid one instantiation per pair.
#if CURSIV_HAS_BUILTIN(__is_same)
#define CURSIV_IS_SAME(T, U) __is_same(T, U)
#else
#include <type_traits>
#define CURSIV_IS_SAME(T, U) ::std::is_same_v<T, U>
#endif

// The Nth type of a pack. typelist uses indexed bases without this builtin.
#if CURSIV_HAS_BUILTIN(__type_pack_element)
#define CURSIV_PACK_ELEMENT(I, ...) __type_pack_element<I, __VA_ARGS__>
#endif

// Hints, never semantics: an empty fallback costs code size and changes no
// answer.

#if defined(__GNUC__) || defined(__clang__)
#define CURSIV_COLD [[gnu::cold]]
#else
#define CURSIV_COLD
#endif

#if defined(__GNUC__) || defined(__clang__)
#define CURSIV_NOINLINE [[gnu::noinline]]
#elif defined(_MSC_VER)
#define CURSIV_NOINLINE __declspec(noinline)
#else
#define CURSIV_NOINLINE
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define CURSIV_UNREACHABLE() __assume(0)
#else
#define CURSIV_UNREACHABLE() __builtin_unreachable()
#endif

// Forced only where the compiler optimizes: unoptimised, GCC refuses tail
// calls at the end of long chains of forced inlines.
#if (defined(__GNUC__) || defined(__clang__)) && defined(__OPTIMIZE__)
#define CURSIV_ALWAYS_INLINE __attribute__((always_inline))
#else
#define CURSIV_ALWAYS_INLINE
#endif

// Inlines the calls of the statement it marks, on Clang only: for a library
// call that Clang's inliner leaves out of line on a per-node path.
#if defined(__clang__) && defined(__OPTIMIZE__)
#define CURSIV_INLINE_CALLS [[clang::always_inline]]
#else
#define CURSIV_INLINE_CALLS
#endif

// A callee that saves no register for its caller: a call into it costs the
// caller its own live registers, not the callee's whole set.
#if defined(__x86_64__) && defined(__has_attribute)
#if __has_attribute(preserve_none)
#define CURSIV_PRESERVE_NONE __attribute__((preserve_none))
#endif
#endif
#ifndef CURSIV_PRESERVE_NONE
#define CURSIV_PRESERVE_NONE
#endif

// A call the compiler makes a jump or refuses: left undefined where it is not
// guaranteed, since a plain call grows the stack at every use. Clang for wasm
// without `-mtail-call` drops the attribute with a mere warning.
#if defined(__wasm__) && !defined(__wasm_tail_call__)
#elif defined(__clang__)
#if __has_cpp_attribute(clang::musttail)
#define CURSIV_MUSTTAIL [[clang::musttail]]
#endif
#elif defined(__GNUC__)
#if __has_cpp_attribute(gnu::musttail)
#define CURSIV_MUSTTAIL [[gnu::musttail]]
#endif
#elif defined(_MSC_VER) && !defined(_M_ARM64EC)
#if (defined(_M_X64) && _MSC_VER >= 1950) || (defined(_M_ARM64) && _MSC_VER >= 1952)
#define CURSIV_MUSTTAIL [[msvc::musttail]]
#endif
#endif
