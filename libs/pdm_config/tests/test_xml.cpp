// The XML reader: what a .pdm file uses, and everything that should not get past it.
#include <string>

#include "mctest/test.h"
#include "pdm_config/xml.h"

using namespace pdm_config;

namespace
{

// The error for a document, or "" if it was read.
std::string error_of(std::string_view text)
{
    try
    {
        (void)xml::parse(text);
    }
    catch (const ConfigError& e)
    {
        return e.what();
    }
    return "";
}

constexpr bool reads_in_a_constant_expression()
{
    const xml::Element root = xml::parse("<?xml version=\"1.0\"?>\n<a x='1'><b/>t&lt;<!-- no --><c y=\"&#x41;\"></c></a>\n");
    return root.tag == "a" && *root.attribute("x") == "1" && root.children.size() == 2 && root.text == "t<" &&
           *root.children[1].attribute("y") == "A" && root.children[1].line == 2;
}
static_assert(reads_in_a_constant_expression());

} // namespace

TEST(xml_line_ends_and_cdata)
{
    // Outside CDATA a CR LF is a newline; inside, PDM Manager's comments keep it.
    CHECK_EQ(xml::parse("<a>x\r\ny\rz</a>").text, "x\ny\nz");
    CHECK_EQ(xml::parse("<a><![CDATA[x\r\n<&]]></a>").text, "x\r\n<&");
    CHECK_EQ(*xml::parse("<a b='1\r\n2\t3'/>").attribute("b"), "1 2 3");
}

TEST(xml_entities)
{
    CHECK_EQ(xml::parse("<a>&amp;&lt;&gt;&quot;&apos;</a>").text, "&<>\"'");
    CHECK_EQ(xml::parse("<a>&#176;&#x20AC;&#x1F600;</a>").text, "\xC2\xB0\xE2\x82\xAC\xF0\x9F\x98\x80");
    for (const char* bad : { "&", "&amp", "&nope;", "&#;", "&#x;", "&#0;", "&#xD800;", "&#x110000;", "&#99999999999;", "&#x4G;" })
    {
        const std::string text = std::string("<a>") + bad + "</a>";
        mctest::check(!error_of(text).empty() || std::string_view(bad).empty(), std::string("refuses ") + bad);
    }
    CHECK_EQ(xml::escape("a<b>&\"c"), "a&lt;b&gt;&amp;&quot;c");
}

TEST(xml_refuses_malformed_documents)
{
    for (const char* bad : { "", "   ", "text", "<", "<a", "<a>", "<a><b></a></b>", "<a></b>", "<a/><b/>", "<a/>x", "<a b/>",
             "<a b=1/>", "<a b='1/>", "<a b='1' b='2'/>", "<a b='1'c='2'/>", "<a b='<'/>", "<a><!-- </a>", "<a><![CDATA[x</a>",
             "<!DOCTYPE a><a/>", "<a><?pi </a>", "<a / >", "< a/>", "<a></a", "<?xml version='1.0'" })
    {
        mctest::check(!error_of(bad).empty(), std::string("refuses ") + bad);
    }
    // Every prefix of a good document is a bad one, and none may run off the end.
    const std::string good = "<?xml version=\"1.0\"?><a b=\"&amp;\"><!-- c --><d><![CDATA[e]]></d></a>";
    CHECK_EQ(error_of(good), "");
    for (size_t n = 0; n < good.size(); ++n)
    {
        mctest::check(!error_of(good.substr(0, n)).empty(), "refuses a document cut at " + std::to_string(n));
    }
}

TEST(xml_errors_say_where)
{
    CHECK_EQ(error_of("<a>\n<b>\n</c>\n</a>"), "line 3: the end tag does not match <b> of line 2");
    CHECK_EQ(error_of("<a>\n\n<b x='&zz;'/></a>"), "line 3: unknown entity &zz;");
}

TEST(xml_depth_is_limited)
{
    std::string deep;
    for (int i = 0; i < 100000; ++i)
    {
        deep += "<a>";
    }
    CHECK(error_of(deep).contains("nested too deeply"));
}
