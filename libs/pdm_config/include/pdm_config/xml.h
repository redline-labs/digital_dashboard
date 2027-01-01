// SPDX-License-Identifier: GPL-3.0-or-later
//
// As much XML as a .pdm file uses: elements, attributes, text, CDATA, comments
// and the five named entities. No DTD and no namespaces; a document with either
// is refused. constexpr, so a configuration can be written in a test and checked
// by the compiler.
#ifndef PDM_CONFIG_XML_H
#define PDM_CONFIG_XML_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pdm_config/decimal.h"
#include "pdm_config/error.h"

namespace pdm_config::xml
{

struct Element
{
    std::string tag;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::vector<Element> children;
    // All character data directly inside it. A carriage return survives only in
    // CDATA, which is where PDM Manager puts comments.
    std::string text;
    size_t line = 0;

    constexpr const std::string* attribute(std::string_view name) const
    {
        for (const auto& [key, value] : attributes)
        {
            if (key == name)
            {
                return &value;
            }
        }
        return nullptr;
    }

    constexpr void set(std::string_view name, std::string value)
    {
        for (auto& [key, old] : attributes)
        {
            if (key == name)
            {
                old = std::move(value);
                return;
            }
        }
        attributes.emplace_back(std::string(name), std::move(value));
    }
};

[[noreturn]] constexpr void fail(size_t line, std::string_view what)
{
    throw ConfigError("line " + decimal::integer(line) + ": " + std::string(what));
}

namespace detail
{

class Parser
{
public:
    constexpr explicit Parser(std::string_view text) : text_(text)
    {
    }

    constexpr Element document()
    {
        skip("\xEF\xBB\xBF");
        skip_misc();
        if (!starts("<"))
        {
            error("not an XML document");
        }
        Element root = element(0);
        skip_misc();
        if (at_ != text_.size())
        {
            error("text after the end of the document");
        }
        return root;
    }

private:
    // Deeper than any configuration, and shallow enough for the stack.
    static constexpr int kMaxDepth = 64;

    [[noreturn]] constexpr void error(std::string_view what) const
    {
        fail(line_, what);
    }

    constexpr bool starts(std::string_view what) const
    {
        return text_.substr(at_).starts_with(what);
    }

    constexpr void advance(size_t count)
    {
        for (; count > 0; --count)
        {
            line_ += text_[at_++] == '\n' ? 1U : 0U;
        }
    }

    constexpr bool skip(std::string_view what)
    {
        if (!starts(what))
        {
            return false;
        }
        advance(what.size());
        return true;
    }

    constexpr void expect(std::string_view what)
    {
        if (!skip(what))
        {
            error("expected '" + std::string(what) + "'");
        }
    }

    static constexpr bool is_space(char c)
    {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    }

    constexpr bool skip_space()
    {
        const size_t from = at_;
        while (at_ < text_.size() && is_space(text_[at_]))
        {
            advance(1);
        }
        return at_ != from;
    }

    // The text up to `end`, which is skipped too.
    constexpr std::string_view until(std::string_view end, std::string_view what)
    {
        const size_t found = text_.find(end, at_);
        if (found == std::string_view::npos)
        {
            error(std::string(what) + " has no end");
        }
        const std::string_view out = text_.substr(at_, found - at_);
        advance(out.size() + end.size());
        return out;
    }

    constexpr bool skip_comment()
    {
        if (!skip("<!--"))
        {
            return false;
        }
        until("-->", "a comment");
        return true;
    }

    constexpr bool skip_instruction()
    {
        if (!skip("<?"))
        {
            return false;
        }
        until("?>", "a processing instruction");
        return true;
    }

    constexpr void skip_misc()
    {
        while (skip_space() || skip_comment() || skip_instruction())
        {
        }
        if (starts("<!"))
        {
            error("a document type is not allowed here");
        }
    }

    constexpr std::string name()
    {
        const size_t from = at_;
        while (at_ < text_.size() && !is_space(text_[at_]) && !std::string_view("<>/=\"'&?!").contains(text_[at_]))
        {
            advance(1);
        }
        if (at_ == from)
        {
            error("expected a name");
        }
        return std::string(text_.substr(from, at_ - from));
    }

    static constexpr void append_utf8(std::string& out, uint32_t code)
    {
        const auto put = [&](uint32_t byte) { out += static_cast<char>(byte); };
        if (code < 0x80)
        {
            put(code);
        }
        else if (code < 0x800)
        {
            put(0xC0 | (code >> 6));
            put(0x80 | (code & 0x3F));
        }
        else if (code < 0x10000)
        {
            put(0xE0 | (code >> 12));
            put(0x80 | ((code >> 6) & 0x3F));
            put(0x80 | (code & 0x3F));
        }
        else
        {
            put(0xF0 | (code >> 18));
            put(0x80 | ((code >> 12) & 0x3F));
            put(0x80 | ((code >> 6) & 0x3F));
            put(0x80 | (code & 0x3F));
        }
    }

    constexpr void entity(std::string& out)
    {
        expect("&");
        const std::string_view body = until(";", "an entity");
        if (body == "amp")
        {
            out += '&';
        }
        else if (body == "lt")
        {
            out += '<';
        }
        else if (body == "gt")
        {
            out += '>';
        }
        else if (body == "quot")
        {
            out += '"';
        }
        else if (body == "apos")
        {
            out += '\'';
        }
        else if (body.starts_with("#"))
        {
            const bool hex = body.starts_with("#x");
            const std::string_view digits = body.substr(hex ? 2 : 1);
            uint32_t code = 0;
            for (const char c : digits)
            {
                uint32_t digit = 99;
                if (c >= '0' && c <= '9')
                {
                    digit = static_cast<uint32_t>(c - '0');
                }
                else if (hex && c >= 'a' && c <= 'f')
                {
                    digit = static_cast<uint32_t>(c - 'a') + 10;
                }
                else if (hex && c >= 'A' && c <= 'F')
                {
                    digit = static_cast<uint32_t>(c - 'A') + 10;
                }
                code = digit == 99 ? 0x110000 : code * (hex ? 16 : 10) + digit;
                if (code > 0x10FFFF)
                {
                    error("a character reference that is no character");
                }
            }
            if (code == 0 || (code >= 0xD800 && code < 0xE000))
            {
                error("a character reference that is no character");
            }
            append_utf8(out, code);
        }
        else
        {
            error("unknown entity &" + std::string(body) + ";");
        }
    }

    // One character, with line ends as XML has them: CR LF and CR are LF.
    constexpr char character()
    {
        const char c = text_[at_];
        advance(1);
        if (c != '\r')
        {
            return c;
        }
        skip("\n");
        return '\n';
    }

    constexpr std::string quoted()
    {
        const bool single = starts("'");
        if (!single && !starts("\""))
        {
            error("expected a quoted value");
        }
        const char quote = single ? '\'' : '"';
        advance(1);
        std::string out;
        while (at_ < text_.size() && text_[at_] != quote)
        {
            if (text_[at_] == '<')
            {
                error("'<' in an attribute");
            }
            if (text_[at_] == '&')
            {
                entity(out);
                continue;
            }
            const char c = character();
            out += is_space(c) ? ' ' : c;
        }
        if (at_ == text_.size())
        {
            error("an attribute has no end");
        }
        advance(1);
        return out;
    }

    constexpr Element element(int depth)
    {
        if (depth > kMaxDepth)
        {
            error("nested too deeply");
        }
        Element out;
        out.line = line_;
        expect("<");
        out.tag = name();
        for (;;)
        {
            const bool spaced = skip_space();
            if (skip("/>"))
            {
                return out;
            }
            if (skip(">"))
            {
                break;
            }
            if (!spaced)
            {
                error("expected '>'");
            }
            std::string key = name();
            skip_space();
            expect("=");
            skip_space();
            if (out.attribute(key) != nullptr)
            {
                error("attribute " + key + " is given twice");
            }
            out.attributes.emplace_back(std::move(key), quoted());
        }
        while (!skip("</"))
        {
            if (at_ == text_.size())
            {
                error("<" + out.tag + "> of line " + decimal::integer(out.line) + " has no end");
            }
            if (skip("<![CDATA["))
            {
                out.text += until("]]>", "a CDATA section");
            }
            else if (starts("<!--"))
            {
                skip_comment();
            }
            else if (starts("<?"))
            {
                skip_instruction();
            }
            else if (starts("<"))
            {
                out.children.push_back(element(depth + 1));
            }
            else if (starts("&"))
            {
                entity(out.text);
            }
            else
            {
                out.text += character();
            }
        }
        if (name() != out.tag)
        {
            error("the end tag does not match <" + out.tag + "> of line " + decimal::integer(out.line));
        }
        skip_space();
        expect(">");
        return out;
    }

    std::string_view text_;
    size_t at_ = 0;
    size_t line_ = 1;
};

} // namespace detail

constexpr Element parse(std::string_view text)
{
    return detail::Parser(text).document();
}

constexpr std::string escape(std::string_view text)
{
    std::string out;
    for (const char c : text)
    {
        switch (c)
        {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        default:
            out += c;
        }
    }
    return out;
}

} // namespace pdm_config::xml

#endif // PDM_CONFIG_XML_H
