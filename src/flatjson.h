#pragma once
// src/flatjson.h - petit JSON « plat » pour Sodium Lite : un objet { "clé": valeur, ... } sans tableaux ni objets imbriqués.
//   Utilisé par la DLL (config.json, configs\<nom>.json) et par l'injecteur (injector.json).
//   Lecture : chaque valeur devient du texte (les guillemets enlevés ; true / false deviennent "1" / "0").
//   Écriture : Writer garde l'ordre des clés et indente (lisible dans le Bloc-notes).
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

namespace flatjson
{
using Map = std::map<std::string, std::string>;

// texte -> chaîne JSON entre guillemets (\" \\ et caractères de contrôle échappés)
inline std::string Quote(const std::string &s)
{
    std::string o = "\"";
    for (unsigned char c : s)
    {
        if (c == '"' || c == '\\')
            o += '\\', o += (char)c;
        else if (c == '\n')
            o += "\\n";
        else if (c == '\r')
            o += "\\r";
        else if (c == '\t')
            o += "\\t";
        else if (c < 0x20)
        {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        }
        else
            o += (char)c;
    }
    return o + "\"";
}

// \uXXXX -> UTF-8
inline void PutUtf8(std::string &o, unsigned cp)
{
    if (cp < 0x80)
        o += (char)cp;
    else if (cp < 0x800)
        o += (char)(0xC0 | (cp >> 6)), o += (char)(0x80 | (cp & 0x3F));
    else
        o += (char)(0xE0 | (cp >> 12)), o += (char)(0x80 | ((cp >> 6) & 0x3F)), o += (char)(0x80 | (cp & 0x3F));
}

inline Map Parse(const std::string &j)
{
    Map m;
    size_t i = 0;
    auto ws = [&] {
        while (i < j.size() && (j[i] == ' ' || j[i] == '\t' || j[i] == '\r' || j[i] == '\n' || j[i] == ','))
            ++i;
    };
    auto str = [&](std::string &out) { // i est sur le guillemet ouvrant
        ++i;
        while (i < j.size() && j[i] != '"')
        {
            if (j[i] == '\\' && i + 1 < j.size())
            {
                const char e = j[++i];
                if (e == 'n') out += '\n';
                else if (e == 'r') out += '\r';
                else if (e == 't') out += '\t';
                else if (e == 'u' && i + 4 < j.size())
                    PutUtf8(out, (unsigned)strtoul(j.substr(i + 1, 4).c_str(), nullptr, 16)), i += 4;
                else
                    out += e; // \" \\ \/
                ++i;
            }
            else
                out += j[i++];
        }
        ++i; // guillemet fermant
    };
    ws();
    if (i < j.size() && j[i] == '{')
        ++i;
    for (;;)
    {
        ws();
        if (i >= j.size() || j[i] == '}' || j[i] != '"')
            break;
        std::string k, v;
        str(k);
        ws();
        if (i < j.size() && j[i] == ':')
            ++i;
        ws();
        if (i < j.size() && j[i] == '"')
            str(v);
        else
        {
            while (i < j.size() && j[i] != ',' && j[i] != '}' && j[i] != '\n' && j[i] != '\r')
                v += j[i++];
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t'))
                v.pop_back();
            if (v == "true")
                v = "1";
            else if (v == "false" || v == "null")
                v = v == "false" ? "0" : "";
        }
        m[k] = v;
    }
    return m;
}

// écriture dans l'ordre des appels : { "a": 1, "b": "texte" }
struct Writer
{
    std::string out = "{\n";
    bool first = true;
    void Raw(const char *k, const std::string &v)
    {
        out += first ? "" : ",\n";
        first = false;
        out += "  " + Quote(k) + ": " + v;
    }
    void Str(const char *k, const std::string &v) { Raw(k, Quote(v)); }
    void Int(const char *k, int v) { Raw(k, std::to_string(v)); }
    void Bool(const char *k, bool v) { Raw(k, v ? "true" : "false"); }
    void Num(const char *k, float v, int decimals)
    {
        char b[32];
        snprintf(b, sizeof b, "%.*f", decimals, v);
        Raw(k, b);
    }
    std::string Done() const { return out + "\n}\n"; }
};

inline bool ReadAll(const std::wstring &path, std::string &out)
{
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f)
        return false;
    char b[4096];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;)
        out.append(b, n);
    fclose(f);
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        out.erase(0, 3); // BOM UTF-8 (fichier réenregistré par le Bloc-notes)
    return true;
}

inline bool WriteAll(const std::wstring &path, const std::string &text)
{
    FILE *f = _wfopen(path.c_str(), L"wb");
    if (!f)
        return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    return ok;
}

inline Map Load(const std::wstring &path)
{
    std::string t;
    return ReadAll(path, t) ? Parse(t) : Map{};
}
} // namespace flatjson
