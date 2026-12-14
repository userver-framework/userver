# Building and uploading userver docs

## Requirement 📋

The build was tested on Ubuntu 22.04 (and macOS Ventura 13.5 for development purposes)

## Instruction 🧾

1. install dependencies:
   ```shell
   sudo apt install make graphviz
   ```

2. run cmake with options:
   ```shell
   -DUSERVER_BUILD_ALL_COMPONENTS=1 \
   -DUSERVER_BUILD_TESTS=1 \
   -DUSERVER_BUILD_SAMPLES=1 \
   -DCMAKE_CXX_STANDARD=20 \
   -DUSERVER_DEBUG_INFO_COMPRESSION=z \
   -DCMAKE_BUILD_TYPE=Debug \
   -DCMAKE_C_COMPILER=... \
   -DCMAKE_CXX_COMPILER=...
   ```
   (you might want to add some options depending on your environment)

3. in userver folder run:
   ```shell
   make docs BUILD_DIR=/absolute/path/to/build_dir
   make docs-upload BUILD_DIR=/absolute/path/to/build_dir
   ```
   or
   ```shell
   make docs-internal BUILD_DIR=/absolute/path/to/build_dir
   make docs-internal-upload BUILD_DIR=/absolute/path/to/build_dir OAUTH_TOKEN=...
   ```

4. docs will appear in `$BUILD_DIR/docs`, warnings will be printed to `$BUILD_DIR/doxygen.err.log`

   The docs build always downloads the `develop` branch of
   [yandex-taxi-testsuite](https://github.com/yandex/yandex-taxi-testsuite)
   into `scripts/docs/en/testsuite` and feeds it to Doxygen so that
   `@ref testsuite...` fixture links resolve.

## How to develop? 🛠️

For a local preview without Yandex Metrica, build into a separate configured build directory:

```shell
DOCS_LOCAL_PREVIEW=1 make docs BUILD_DIR=/absolute/path/to/local_build_dir
```

This omits both the analytics script and the tracking pixel for visitors with JavaScript disabled.
Use the regular build from step 3 for publication.

After building the documentation, you can add hard links to the files to be changed. For example, I'm going to change `customdoxygen.css`:

```
frontend@PC:~/Desktop/userver$ rm docs/html/customdoxygen.css
frontend@PC:~/Desktop/userver$ ln scripts/docs/customdoxygen.css docs/html/customdoxygen.css
```

Now it is possible to use tools like [LiveServer](https://marketplace.visualstudio.com/items?itemName=ritwickdey.LiveServer)

### Checking the documentation frontend

- Serve the generated HTML locally. With no charset in the HTTP response, the landing page should still show 🐙 next to the first code example.
- Use Tab on the landing page. The focused rating star should have a visible outline, and Tab should skip the feedback form link until a rating is selected.
- Open a documentation page at 320 CSS pixels wide. Check that the search placeholder and menu icon fit, then focus the menu toggle and press Space. The open menu should fit inside the viewport.
- Widen the same tab to 1440 CSS pixels without reloading. The navigation links should appear. Narrow the window again and check that the toggle still opens and closes the menu.
- Emulate reduced motion in the browser's rendering settings and type into the search field. The results should appear without animation.
