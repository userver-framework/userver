#include <userver/utest/utest.hpp>

#include <string>
#include <string_view>

#include <server/http/multipart_form_data_parser.hpp>

USERVER_NAMESPACE_BEGIN

TEST(MultipartFormDataParser, ContentType) {
    namespace sh = server::http;
    EXPECT_TRUE(sh::IsMultipartFormDataContentType("multipart/form-data"));
    EXPECT_TRUE(sh::IsMultipartFormDataContentType(
        "multipart/form-data; "
        "boundary=------------------------8099aaf9723cd601"
    ));
    EXPECT_FALSE(sh::IsMultipartFormDataContentType("multipart/form-data-bad"));
    EXPECT_FALSE(sh::IsMultipartFormDataContentType(
        "multipart/form-data-bad; "
        "boundary=------------------------8099aaf9723cd601"
    ));
}

void DoParseOkTest(const std::string& content_type, const std::string& body, std::optional<bool> strict_cr_lf = {}) {
    namespace sh = server::http;
    sh::FormDataArgs form_data_args;
    if (strict_cr_lf) {
        ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args, *strict_cr_lf));
    } else {
        ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    }
    EXPECT_EQ(form_data_args.size(), 2);

    sh::FormDataArg arg_text;
    arg_text.value = "default";
    arg_text.content_disposition = R"(form-data; name="text")";
    EXPECT_EQ(form_data_args["text"], std::vector{arg_text});
    EXPECT_EQ(form_data_args["text"].front().Charset(), "UTF-8");

    sh::FormDataArg arg_file_html;
    arg_file_html.value = "<!DOCTYPE html><title>Content of a.html.</title>\n";
    arg_file_html.content_disposition = R"(form-data; name="file1"; filename="a.html")";
    arg_file_html.filename = "a.html";
    arg_file_html.content_type = "text/html";

    sh::FormDataArg arg_file_txt;
    arg_file_txt.value = "Content of a.txt.\n";
    arg_file_txt.content_disposition = R"(form-data; name="file1"; filename="a.txt")";
    arg_file_txt.filename = "a.txt";
    arg_file_txt.content_type = "text/plain";

    auto file1_files = std::vector{arg_file_html, arg_file_txt};
    ASSERT_EQ(form_data_args["file1"].size(), file1_files.size());
    EXPECT_EQ(form_data_args["file1"][0], file1_files[0])
        << "parsed {" << form_data_args["file1"][0].ToDebugString() << "} instead of {"
        << file1_files[0].ToDebugString() << '}';
    EXPECT_EQ(form_data_args["file1"][1], file1_files[1])
        << "parsed {" << form_data_args["file1"][1].ToDebugString() << "} instead of {"
        << file1_files[1].ToDebugString() << '}';
    EXPECT_EQ(form_data_args["file1"], file1_files);
}

TEST(MultipartFormDataParser, ParseOk) {
    const std::string content_type = "multipart/form-data; boundary=------------------------8099aaf9723cd601";
    const std::string body =
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"text\"\r\n"
        "\r\n"
        "default\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.html\"\r\n"
        "Content-Type: text/html\r\n"
        "\r\n"
        "<!DOCTYPE html><title>Content of a.html.</title>\n\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "Content of a.txt.\n\r\n"
        "--------------------------8099aaf9723cd601--\r\n";

    DoParseOkTest(content_type, body);
    DoParseOkTest(content_type, body, true);
}

TEST(MultipartFormDataParser, ParseOkBoundaryQuoted) {
    const std::string content_type =
        "multipart/form-data; "
        "boundary=\"------------------------8099aaf9723cd601\"";
    const std::string body =
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"text\"\r\n"
        "\r\n"
        "default\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.html\"\r\n"
        "Content-Type: text/html\r\n"
        "\r\n"
        "<!DOCTYPE html><title>Content of a.html.</title>\n\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "Content of a.txt.\n\r\n"
        "--------------------------8099aaf9723cd601--\r\n";

    DoParseOkTest(content_type, body);
    DoParseOkTest(content_type, body, true);
}

TEST(MultipartFormDataParser, ParseNonStrictCrEol) {
    const std::string content_type = "multipart/form-data; boundary=------------------------8099aaf9723cd601";
    const std::string body =
        "--------------------------8099aaf9723cd601\r"
        "Content-Disposition: form-data; name=\"text\"\r"
        "\r"
        "default\r"
        "--------------------------8099aaf9723cd601\r"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.html\"\r"
        "Content-Type: text/html\r"
        "\r"
        "<!DOCTYPE html><title>Content of a.html.</title>\n\r"
        "--------------------------8099aaf9723cd601\r"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\r"
        "Content-Type: text/plain\r"
        "\r"
        "Content of a.txt.\n\r"
        "--------------------------8099aaf9723cd601--\r";

    DoParseOkTest(content_type, body);
    DoParseOkTest(content_type, body, false);
}

TEST(MultipartFormDataParser, ParseNonStrictLfEol) {
    const std::string content_type = "multipart/form-data; boundary=------------------------8099aaf9723cd601";
    const std::string body =
        "--------------------------8099aaf9723cd601\n"
        "Content-Disposition: form-data; name=\"text\"\n"
        "\n"
        "default\n"
        "--------------------------8099aaf9723cd601\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.html\"\n"
        "Content-Type: text/html\n"
        "\n"
        "<!DOCTYPE html><title>Content of a.html.</title>\n\n"
        "--------------------------8099aaf9723cd601\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\n"
        "Content-Type: text/plain\n"
        "\n"
        "Content of a.txt.\n\n"
        "--------------------------8099aaf9723cd601--\n";

    DoParseOkTest(content_type, body);
    DoParseOkTest(content_type, body, false);
}

TEST(MultipartFormDataParser, ParseStrictCrLfError) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary=------------------------8099aaf9723cd601";
    const std::string body =
        "--------------------------8099aaf9723cd601\n"
        "Content-Disposition: form-data; name=\"text\"\n"
        "\n"
        "default\n"
        "--------------------------8099aaf9723cd601\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.html\"\n"
        "Content-Type: text/html\n\n<!DOCTYPE html><title>Content of "
        "a.html.</title>\n"
        "\n"
        "--------------------------8099aaf9723cd601\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\n"
        "Content-Type: text/plain\n"
        "\n"
        "Content of a.txt.\n"
        "\n"
        "--------------------------8099aaf9723cd601--\n";

    sh::FormDataArgs form_data_args;
    ASSERT_FALSE(ParseMultipartFormData(content_type, body, form_data_args, true));
}

TEST(MultipartFormDataParser, ParseLeadingTrailingTrash) {
    const std::string content_type = "multipart/form-data; boundary=------------------------8099aaf9723cd601";
    const std::string body =
        "some trash\r\n"
        "many lines of trash\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"text\"\r\n"
        "\r\n"
        "default\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.html\"\r\n"
        "Content-Type: text/html\r\n"
        "\r\n"
        "<!DOCTYPE html><title>Content of a.html.</title>\n\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "Content of a.txt.\n\r\n"
        "--------------------------8099aaf9723cd601--\r\n"
        "more more trash";

    DoParseOkTest(content_type, body);
    DoParseOkTest(content_type, body, true);
}

TEST(MultipartFormDataParser, ParseLeadingTrailingTrash2) {
    const std::string content_type = "multipart/form-data; boundary=------------------------8099aaf9723cd601";
    const std::string body =
        "Content-Disposition: form-data; name=\"text\"\r\n"
        "\r\n"
        "some trash\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"text\"\r\n"
        "\r\n"
        "default\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.html\"\r\n"
        "Content-Type: text/html\r\n"
        "\r\n"
        "<!DOCTYPE html><title>Content of a.html.</title>\n\r\n"
        "--------------------------8099aaf9723cd601\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "Content of a.txt.\n\r\n"
        "--------------------------8099aaf9723cd601--\r\n"
        "Content-Disposition: form-data; name=\"file1\"; filename=\"a.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "some trash instead of content of a.txt.\r\n";

    DoParseOkTest(content_type, body);
    DoParseOkTest(content_type, body, true);
}

TEST(MultipartFormDataParser, ParseEmptyForm) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary=zzz";
    const std::string body = "--zzz--\r\n";

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_TRUE(form_data_args.empty());
}

void DoParseEmptyData(std::string_view body) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; Boundary=zzz";

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_EQ(form_data_args.size(), 1);

    sh::FormDataArg arg;
    arg.value = "";
    arg.content_type = "text/plain";
    arg.content_disposition = "form-data; name=arg";
    EXPECT_EQ(form_data_args["arg"], std::vector{arg})
        << "parsed {" << form_data_args["arg"][0].ToDebugString() << "} instead of {" << arg.ToDebugString() << '}';
}

TEST(MultipartFormDataParser, ParseEmptyData) {
    const std::string body =
        "--zzz\r\n"
        "Content-Disposition: form-data; name=arg\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "\r\n"
        "--zzz--\r\n";
    DoParseEmptyData(body);
}

TEST(MultipartFormDataParser, ParseEmptyDataNoFinalCrLf) {
    const std::string body =
        "--zzz\r\n"
        "Content-Disposition: form-data; name=arg\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "\r\n"
        "--zzz--";
    DoParseEmptyData(body);
}

TEST(MultipartFormDataParser, NoFinalCrLf2) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary=zzz";
    const std::string no_final_cr_lf = "--zzz--";
    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, no_final_cr_lf, form_data_args));
    EXPECT_TRUE(form_data_args.empty());
}

TEST(MultipartFormDataParser, ParseNonUsAsciiCharsInHeaders) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; Boundary=zzz";
    const std::string body =
        "--zzz\r\n"
        "Content-Disposition: form-data; name=arg; filename=\"имя файла.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "содержимое файла\r\n"
        "--zzz--\r\n";

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_EQ(form_data_args.size(), 1);

    sh::FormDataArg arg;
    arg.value = "содержимое файла";
    arg.content_type = "text/plain";
    arg.content_disposition = "form-data; name=arg; filename=\"имя файла.txt\"";
    arg.filename = "имя файла.txt";
    EXPECT_EQ(form_data_args["arg"], std::vector{arg})
        << "parsed {" << form_data_args["arg"][0].ToDebugString() << "} instead of {" << arg.ToDebugString() << '}';
}

TEST(MultipartFormDataParser, ParseFileWithoutEolnEnding) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; Boundary=zzz";
    const char body_chars[] =
        "--zzz\r\n"
        "Content-Disposition: form-data; name=arg; filename=\"x.txt\"\r\n"
        "\r\n"
        "lines of\nfile content\0\r\n"
        "\r\r\n"
        "\r-\r\n"
        "-\r-\n-without\r\n"
        "--eoln in the end\r\n"
        "--zzz--\r\n";
    const std::string body{std::begin(body_chars), std::prev(std::end(body_chars))};

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_EQ(form_data_args.size(), 1);

    sh::FormDataArg arg;
    const char expected_value_chars[] =
        "lines of\nfile content\0\r\n\r\r\n\r-\r\n-\r-\n-without\r\n--eoln in "
        "the end";
    const std::string expected_value{std::begin(expected_value_chars), std::prev(std::end(expected_value_chars))};
    arg.value = expected_value;
    arg.content_disposition = "form-data; name=arg; filename=\"x.txt\"";
    arg.filename = "x.txt";
    EXPECT_EQ(form_data_args["arg"], std::vector{arg})
        << "parsed {" << form_data_args["arg"][0].ToDebugString() << "} instead of {" << arg.ToDebugString() << '}';
}

TEST(MultipartFormDataParser, ParseExtraSpaces) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary= zzz ";
    const std::string body =
        "--zzz\t  \t \r\n"
        "Content-Disposition:  \t \tform-data \t ; name  = \t\t \targ1 \t \r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        " some text \r\n"
        "--zzz  \t \r\n"
        "Content-Disposition: form-data; name=\" arg2 \"\r\nContent-Type: "
        "text/plain\r\n"
        "\r\n"
        "some text2\r\n"
        "--zzz-- \r\n";

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_EQ(form_data_args.size(), 2);

    sh::FormDataArg arg1;
    arg1.value = " some text ";
    arg1.content_type = "text/plain";
    arg1.content_disposition = "form-data \t ; name  = \t\t \targ1";
    ASSERT_TRUE(form_data_args.count("arg1"));
    EXPECT_EQ(form_data_args["arg1"], std::vector{arg1})
        << "parsed {" << form_data_args["arg1"][0].ToDebugString() << "} instead of {" << arg1.ToDebugString() << '}';

    sh::FormDataArg arg2;
    arg2.value = "some text2";
    arg2.content_type = "text/plain";
    arg2.content_disposition = "form-data; name=\" arg2 \"";
    EXPECT_EQ(form_data_args[" arg2 "], std::vector{arg2})
        << "parsed {" << form_data_args[" arg2 "][0].ToDebugString() << "} instead of {" << arg2.ToDebugString() << '}';
}

TEST(MultipartFormDataParser, ParseCharset) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary=xxxxxx";
    const std::string body =
        "--xxxxxx\r\n"
        "Content-Disposition: Form-Data; name=\"arg1\"\r\n"
        "Content-Type: text/plain; charset=iso-8859-1\r\n"
        "\r\n"
        "some text\r\n"
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=arg2; filename=\"a2.txt\"\r\n"
        "Content-Type: text/html; charset=koi8-r\r\n"
        "\r\n"
        "some koi8-r text\n\r\n"
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"arg3\"; filename=\"a3.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "Content of a3.txt.\n\r\n"
        "--xxxxxx--\r\n";

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_EQ(form_data_args.size(), 3);

    ASSERT_FALSE(form_data_args["arg1"].empty());
    EXPECT_EQ(form_data_args["arg1"].front().Charset(), "iso-8859-1");

    ASSERT_FALSE(form_data_args["arg2"].empty());
    EXPECT_EQ(form_data_args["arg2"].front().Charset(), "koi8-r");

    ASSERT_FALSE(form_data_args["arg3"].empty());
    EXPECT_EQ(form_data_args["arg3"].front().Charset(), "UTF-8");
}

TEST(MultipartFormDataParser, ParseCharsetArgDefault) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary=xxxxxx";
    const std::string body =
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"arg1\"\r\n"
        "Content-Type: text/plain; charset=iso-8859-1\r\n"
        "\r\n"
        "some text\r\n"
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"arg2\"; filename=\"a2.txt\"\r\n"
        "Content-Type: text/html; charset=koi8-r\r\n"
        "\r\n"
        "some koi8-r text\n\r\n"
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"arg3\"; filename=\"a3.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "Content of a3.txt.\n\r\n"
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"_charset_\"\r\n"
        "\r\n"
        "iso-8859-4\r\n"
        "--xxxxxx--\r\n";

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_EQ(form_data_args.size(), 3);

    ASSERT_FALSE(form_data_args["arg1"].empty());
    EXPECT_EQ(form_data_args["arg1"].front().Charset(), "iso-8859-1");

    ASSERT_FALSE(form_data_args["arg2"].empty());
    EXPECT_EQ(form_data_args["arg2"].front().Charset(), "koi8-r");

    ASSERT_FALSE(form_data_args["arg3"].empty());
    EXPECT_EQ(form_data_args["arg3"].front().Charset(), "iso-8859-4");
}

TEST(MultipartFormDataParser, ParseCharsetContentTypeDefault) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary=xxxxxx; charset=iso-8859-4";
    const std::string body =
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"arg1\"\r\n"
        "Content-Type: text/plain; charset=iso-8859-1\r\n"
        "\r\n"
        "some text\r\n"
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"arg2\"; filename=\"a2.txt\"\r\n"
        "Content-Type: text/html; charset=koi8-r\r\n"
        "\r\n"
        "some koi8-r text\n\r\n"
        "--xxxxxx\r\n"
        "Content-Disposition: form-data; name=\"arg3\"; filename=\"a3.txt\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "Content of a3.txt.\n\r\n"
        "--xxxxxx--\r\n";

    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args));
    EXPECT_EQ(form_data_args.size(), 3);

    ASSERT_FALSE(form_data_args["arg1"].empty());
    EXPECT_EQ(form_data_args["arg1"].front().Charset(), "iso-8859-1");

    ASSERT_FALSE(form_data_args["arg2"].empty());
    EXPECT_EQ(form_data_args["arg2"].front().Charset(), "koi8-r");

    ASSERT_FALSE(form_data_args["arg3"].empty());
    EXPECT_EQ(form_data_args["arg3"].front().Charset(), "iso-8859-4");
}

TEST(MultipartFormDataParser, ParseErrors) {
    namespace sh = server::http;
    const std::string content_type = "multipart/form-data; boundary=zzz";
    const std::string no_content_disposition_form_data =
        "--zzz\r\n"
        "Content-Disposition: no-form-data; name=\"arg\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "some text\r\n"
        "--zzz--\r\n";
    const std::string no_data =
        "--zzz\r\n"
        "Content-Disposition: form-data; name=\"arg\"\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "--zzz--\r\n";

    sh::FormDataArgs form_data_args;
    ASSERT_FALSE(ParseMultipartFormData(content_type, no_content_disposition_form_data, form_data_args));
    EXPECT_TRUE(form_data_args.empty());

    ASSERT_FALSE(ParseMultipartFormData(content_type, no_data, form_data_args));
    EXPECT_TRUE(form_data_args.empty());
}

TEST(MultipartFormDataParser, RejectsDefaultCharsetFieldExpansion) {
    std::string body =
        "--boundary\r\nContent-Disposition: form-data; name=\"_charset_\"\r\n\r\n" + std::string(1024, 'x') + "\r\n";
    for (unsigned i = 0; i < 8; ++i) {
        body += "--boundary\r\nContent-Disposition: form-data; name=\"field\"\r\n\r\nx\r\n";
    }
    body += "--boundary--\r\n";
    server::http::FormDataArgs fields;
    EXPECT_FALSE(ParseMultipartFormData("multipart/form-data; boundary=boundary", body, fields));
}

TEST(MultipartFormDataParser, RejectsContentTypeCharsetExpansion) {
    const std::string body =
        "--boundary\r\nContent-Disposition: form-data; "
        "name=\"field\"\r\n\r\nx\r\n--boundary--\r\n";
    server::http::FormDataArgs fields;
    EXPECT_FALSE(ParseMultipartFormData(
        "multipart/form-data; boundary=boundary; charset=" + std::string(1024, 'x'),
        body,
        fields
    ));
}

TEST(MultipartFormDataParser, PreservesRepeatedDefaultCharsetsWithinBodyBudget) {
    std::string body;
    for (unsigned i = 0; i < 8; ++i) {
        body += "--boundary\r\nContent-Disposition: form-data; name=\"field\"\r\n\r\nx\r\n";
    }
    body += "--boundary--\r\n";
    server::http::FormDataArgs fields;
    ASSERT_TRUE(ParseMultipartFormData("multipart/form-data; boundary=boundary; charset=utf-8", body, fields));
    ASSERT_EQ(fields.size(), 1);
    ASSERT_EQ(fields.at("field").size(), 8);
    for (const auto& field : fields.at("field")) {
        EXPECT_EQ(field.Charset(), "utf-8");
        EXPECT_EQ(field.value, "x");
    }
}

namespace {

constexpr std::string_view kArgName = "arg";
constexpr std::string_view kArgValue = "some text";

std::string MakeSingleArgBody(std::string_view content_disposition) {
    return "--zzz\r\nContent-Disposition: " + std::string{content_disposition} + "\r\n\r\n" + std::string{kArgValue} +
           "\r\n--zzz--\r\n";
}

void ExpectSingleArgParsed(const std::string& content_type, const std::string& body) {
    namespace sh = server::http;
    sh::FormDataArgs form_data_args;
    ASSERT_TRUE(ParseMultipartFormData(content_type, body, form_data_args))
        << "content type: '" << content_type << "', body: '" << body << '\'';
    ASSERT_EQ(form_data_args.size(), 1);
    const auto arg = form_data_args.find(kArgName);
    ASSERT_NE(arg, form_data_args.end());
    ASSERT_EQ(arg->second.size(), 1);
    EXPECT_EQ(arg->second.front().value, kArgValue);
}

void ExpectParseFails(const std::string& content_type, const std::string& body) {
    namespace sh = server::http;
    sh::FormDataArgs form_data_args;
    EXPECT_FALSE(ParseMultipartFormData(content_type, body, form_data_args))
        << "content type: '" << content_type << "', body: '" << body << '\'';
}

}  // namespace

TEST(MultipartFormDataParser, ParseEmptyContentTypeParameter) {
    const auto body = MakeSingleArgBody(R"(form-data; name="arg")");

    ExpectSingleArgParsed("multipart/form-data; boundary=zzz;", body);
    ExpectSingleArgParsed("multipart/form-data; boundary=zzz;;", body);
    ExpectSingleArgParsed("multipart/form-data; boundary=zzz; ; ", body);
    ExpectSingleArgParsed("multipart/form-data; ;boundary=zzz", body);
    ExpectSingleArgParsed("multipart/form-data;;boundary=zzz", body);
    ExpectSingleArgParsed("multipart/form-data; boundary=zzz; charset=utf-8;", body);
    ExpectSingleArgParsed("multipart/form-data;boundary=zzz;charset=ISO-8859-1;", body);
}

TEST(MultipartFormDataParser, ParseEmptyContentDispositionParameter) {
    const std::string content_type = "multipart/form-data; boundary=zzz";

    ExpectSingleArgParsed(content_type, MakeSingleArgBody(R"(form-data; name="arg";)"));
    ExpectSingleArgParsed(content_type, MakeSingleArgBody(R"(form-data; name="arg";;)"));
    ExpectSingleArgParsed(content_type, MakeSingleArgBody(R"(form-data; ;name="arg")"));
    ExpectSingleArgParsed(content_type, MakeSingleArgBody(R"(form-data; name="arg"; ; )"));
}

TEST(MultipartFormDataParser, ParseInvalidParametersStillFail) {
    const auto valid_body = MakeSingleArgBody(R"(form-data; name="arg")");

    ExpectParseFails("multipart/form-data; boundary=zzz; novalue", valid_body);
    ExpectParseFails("multipart/form-data; novalue; boundary=zzz", valid_body);
    ExpectParseFails("multipart/form-data; boundary=zzz", MakeSingleArgBody(R"(form-data; name="arg"; novalue)"));

    ExpectParseFails("multipart/form-data;;", valid_body);
    ExpectParseFails("multipart/form-data; boundary=zzz", MakeSingleArgBody("form-data;"));
}

USERVER_NAMESPACE_END
