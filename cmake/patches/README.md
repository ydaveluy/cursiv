# Contributor guide: allocator integration

This directory contains the WASI patch and license for Cursiv's mimalloc
dependency. To configure a language project's allocator, see
[CMake options](../../docs/reference/cmake.md#options).

The dependency is pinned to mimalloc v3.7.2
(`d152301e379fd5040408a9a1f60b4b0db9811ab4`). Each revision has its own source
directory so the WASI patch applies only to its matching revision.
Distributed modules include `mimalloc.LICENSE`.

A threaded module's memory starts at its full size and never grows, so the
patch allocates from the module's initial memory first. It also runs thread
exit through a pthread key when CMake turns pthreads on for the threaded target.
