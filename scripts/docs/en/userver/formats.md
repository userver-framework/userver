## Formats (JSON, YAML, BSON, ...)

Userver provides classes for reading, working with, and serializing various
data formats. Classes for different formats have an almost identical interface.
There are common points for customizing parsers and serializers of custom types.

### `formats::*::Value`
Classes @ref formats::json::Value, @ref formats::bson::Value, @ref yaml_config::YamlConfig
and @ref formats::yaml::Value are intended for non-modifying work with formats
(in other words, for reading data).

Usage Example:

@snippet universal/src/formats/json/value_test.cpp  Sample formats::json::Value usage


### Iterate over formats

To iterate over `formats::*::Value` as object use formats::common::Items:

@snippet universal/src/formats/common/items_test.cpp  Items Example Usage - Simple object


### Customization of `formats::*::Value::As<T>()`

In order for `formats::*::Value` to be able to represent data as a C++ type,
you should write a special function `Parse` for that C++ type. `Parse` should
be located in the namespace of the type or may be located in the
`formats::common` namespace if the type comes from third-party library that you
have no control of:

@snippet universal/src/formats/json/value_test.cpp  Sample formats::json::Value::As<T>() usage

You can write a single parser for all formats, just make it a template:

@snippet universal/src/formats/common/value_test.cpp  Sample formats::*::Value::As<T>() usage

`std::variant` is parsed by trying each alternative, and every alternative that
fails to parse throws and catches an exception. To skip such alternatives without
an exception, write a `MayParseAs` function next to `Parse` that returns `false`
when parsing is certain to fail. The following example customizes @ref formats::parse::MayParseAs.

@snippet universal/src/formats/json/may_parse_test.cpp  Sample formats::parse::MayParseAs customization


### Inline helpers `formats::*::Make*`

To build objects of trivial types, use inline helpers such as
@ref formats::json::MakeArray and @ref formats::json::MakeObject.

@snippet universal/src/formats/json/member_access_test.cpp Sample json inline construction functions

YAML has @ref formats::yaml::MakeArray and @ref formats::yaml::MakeObject.

@snippet universal/src/formats/yaml/inline_test.cpp Sample yaml inline construction functions

BSON has @ref formats::bson::MakeDoc and @ref formats::bson::MakeArray.

@snippet mongo/src/formats/bson/extraction_test.cpp Sample bson inline construction functions

Those inline helper functions usually work slightly faster than `formats::*::ValueBuilder`.
However, if you need a `std::string` with JSON the fastest way would be to use
the @ref formats_streaming_serialization "Streaming Serialization".
Inline helpers could not be customized
for user-provided types, unlike other format building types. Inline helpers
could produce broken value on bad input because they skip some of the checks,
for example a key uniqueness check.


### `formats::*::ValueBuilder`

Classes @ref formats::json::ValueBuilder, @ref formats::bson::ValueBuilder
and @ref formats::yaml::ValueBuilder are designed for building objects of a given format.

Usage Example:

@snippet universal/src/formats/json/value_builder_test.cpp  Sample formats::json::ValueBuilder usage


### Customization of `formats::*::ValueBuilder`
In order for `formats::*::ValueBuilder` to be able to represent a C++ type in
the specified format, you should write a special function `Serialize` for that
C++ type. `Serialize` should be located in the namespace of the type or may be
located in the `formats::common` namespace if the type comes from third-party
library that you have no control of:

@snippet universal/src/formats/json/value_builder_test.cpp  Sample Customization formats::json::ValueBuilder usage

You can write a single serializer for all formats, for make it a template:

@snippet universal/src/formats/common/value_builder_test.cpp  Sample Customization formats::*::ValueBuilder usage


@anchor formats_streaming_serialization
### Streaming Serialization

For runtime-critical code, it is possible to use streaming serializers. They allow you to serialize several times faster than @ref formats::json::ValueBuilder, but should be used carefully because may produce broken format.


At the moment, **stream serialization is implemented only for JSON** via the @ref formats::json::StringBuilder.

In order for stream serialization to work with your data type, you need to define the `WriteToStream` function in the namespace of your type:

@snippet universal/src/formats/json/string_builder_test.cpp  Sample formats::json::StringBuilder usage


Note that you may get **invalid** JSON, since:
* methods `format::json methods::StringBuilder::Key` **do not** check the uniqueness of keys
* `StringBuilder` itself does not put curly brackets, you need to use @ref formats::json::StringBuilder::ObjectGuard
* `StringBuilder` itself does not put square brackets, you need to use @ref formats::json::StringBuilder::ArrayGuard
* You can write any nonsense in JSON using `StringBuilder` methods
* etc.

Test your serializers!


----------

@htmlonly <div class="bottom-nav"> @endhtmlonly
⇦ @ref scripts/docs/en/userver/synchronization.md | @ref scripts/docs/en/userver/logging.md ⇨
@htmlonly </div> @endhtmlonly
