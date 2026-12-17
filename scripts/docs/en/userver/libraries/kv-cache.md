# Local key-value cache

The `userver::kv-cache` library defines a disk/file-backed cache.

## Build and installation

To build the library from source, enable `USERVER_FEATURE_KV_CACHE` and
`USERVER_FEATURE_CORE`. To install it, also enable `USERVER_INSTALL`.
See @ref scripts/docs/en/userver/build/options.md.

For an installed copy of userver, link the `kv-cache` component to your service
target (here, `my_service`) in `CMakeLists.txt`.

```cmake
find_package(userver REQUIRED COMPONENTS kv-cache)
target_link_libraries(my_service PRIVATE userver::kv-cache)
```


----------
