// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// For the jni_* property tests: dex bytes for a list of classes.
#pragma once

#include "property.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace dex {

using Bytes = std::vector<std::uint8_t>;

struct Method {
    std::string name;
    std::vector<std::string> parameters;
    std::string result;
    bool native = false;

    std::string Signature() const {
        std::string text = "(";
        for (const std::string& parameter : parameters) {
            text += parameter;
        }
        return text + ")" + result;
    }
};

struct Class {
    std::string descriptor;
    bool has_data = true;  // an interface without members has none
    std::uint32_t static_fields = 0;
    std::uint32_t instance_fields = 0;
    std::vector<Method> direct;
    std::vector<Method> virtuals;
};

inline void Put16(Bytes& out, std::size_t at, std::uint32_t value) {
    out[at] = static_cast<std::uint8_t>(value);
    out[at + 1] = static_cast<std::uint8_t>(value >> 8);
}
inline void Put32(Bytes& out, std::size_t at, std::uint32_t value) {
    Put16(out, at, value & 0xffff);
    Put16(out, at + 2, value >> 16);
}
inline void AddUleb(Bytes& out, std::uint32_t value) {
    while (value > 0x7f) {
        out.push_back(static_cast<std::uint8_t>(0x80 | (value & 0x7f)));
        value >>= 7;
    }
    out.push_back(static_cast<std::uint8_t>(value));
}

inline std::uint32_t IndexOf(std::vector<std::string>& all, const std::string& text) {
    const auto found = std::find(all.begin(), all.end(), text);
    if (found != all.end()) {
        return static_cast<std::uint32_t>(found - all.begin());
    }
    all.push_back(text);
    return static_cast<std::uint32_t>(all.size() - 1);
}

inline std::uint32_t Units(const std::string& mutf8) {
    std::uint32_t count = 0;
    for (const char c : mutf8) {
        count += (static_cast<unsigned char>(c) & 0xc0) != 0x80 ? 1 : 0;
    }
    return count;
}

// Lays the classes out as dex: the id tables, then the data they point at.
inline Bytes Assemble(prop::Random& random, const std::vector<Class>& classes) {
    std::vector<std::string> strings;
    std::vector<std::string> types;
    struct Proto {
        std::vector<std::uint32_t> parameters;
        std::uint32_t result;
    };
    std::vector<Proto> protos;
    struct Id {
        std::uint32_t owner, proto, name;
    };
    std::vector<Id> ids;
    // Methods of other classes come first, so indexes take two bytes at times.
    const std::uint32_t foreign = random.Chance(20) ? 150 + random.Below(200) : random.Below(4);
    IndexOf(types, "Ljava/lang/Object;");
    protos.push_back(Proto{{}, 0});
    for (std::uint32_t i = 0; i < foreign; ++i) {
        ids.push_back(Id{0, 0, IndexOf(strings, "other")});
    }
    const auto add_ids = [&](const Class& owner, const std::vector<Method>& methods, std::vector<std::uint32_t>& out) {
        for (const Method& method : methods) {
            Proto proto;
            for (const std::string& parameter : method.parameters) {
                proto.parameters.push_back(IndexOf(types, parameter));
            }
            proto.result = IndexOf(types, method.result);
            protos.push_back(proto);
            out.push_back(static_cast<std::uint32_t>(ids.size()));
            ids.push_back(Id{IndexOf(types, owner.descriptor), static_cast<std::uint32_t>(protos.size() - 1),
                             IndexOf(strings, method.name)});
            for (std::uint32_t gap = random.Below(3); gap != 0; --gap) {
                ids.push_back(Id{0, 0, IndexOf(strings, method.name)});  // the same name in another class
            }
        }
    };
    std::vector<std::vector<std::uint32_t>> direct(classes.size());
    std::vector<std::vector<std::uint32_t>> virtuals(classes.size());
    for (std::size_t i = 0; i < classes.size(); ++i) {
        IndexOf(types, classes[i].descriptor);
        add_ids(classes[i], classes[i].direct, direct[i]);
        add_ids(classes[i], classes[i].virtuals, virtuals[i]);
    }
    std::vector<std::uint32_t> type_names;
    for (const std::string& type : types) {
        type_names.push_back(IndexOf(strings, type));
    }

    const std::size_t string_ids = 0x70;
    const std::size_t type_ids = string_ids + strings.size() * 4;
    const std::size_t proto_ids = type_ids + types.size() * 4;
    const std::size_t method_ids = proto_ids + protos.size() * 12;
    const std::size_t class_defs = method_ids + ids.size() * 8;
    Bytes dex(class_defs + classes.size() * 32);
    std::memcpy(dex.data(), "dex\n035", 8);
    const std::uint32_t header[] = {static_cast<std::uint32_t>(strings.size()), string_ids,
                                    static_cast<std::uint32_t>(types.size()),   static_cast<std::uint32_t>(type_ids),
                                    static_cast<std::uint32_t>(protos.size()),  static_cast<std::uint32_t>(proto_ids),
                                    0,                                          0,
                                    static_cast<std::uint32_t>(ids.size()),     static_cast<std::uint32_t>(method_ids),
                                    static_cast<std::uint32_t>(classes.size()), static_cast<std::uint32_t>(class_defs)};
    for (std::size_t i = 0; i < std::size(header); ++i) {
        Put32(dex, 0x38 + i * 4, header[i]);
    }
    for (std::size_t i = 0; i < types.size(); ++i) {
        Put32(dex, type_ids + i * 4, type_names[i]);
    }
    for (std::size_t i = 0; i < protos.size(); ++i) {
        const Proto& proto = protos[i];
        Put32(dex, proto_ids + i * 12 + 4, proto.result);
        if (!proto.parameters.empty()) {
            while (dex.size() % 4 != 0) {
                dex.push_back(0);
            }
            Put32(dex, proto_ids + i * 12 + 8, static_cast<std::uint32_t>(dex.size()));
            const std::size_t at = dex.size();
            dex.resize(at + 4 + proto.parameters.size() * 2);
            Put32(dex, at, static_cast<std::uint32_t>(proto.parameters.size()));
            for (std::size_t j = 0; j < proto.parameters.size(); ++j) {
                Put16(dex, at + 4 + j * 2, proto.parameters[j]);
            }
        }
    }
    for (std::size_t i = 0; i < ids.size(); ++i) {
        Put16(dex, method_ids + i * 8, ids[i].owner);
        Put16(dex, method_ids + i * 8 + 2, ids[i].proto);
        Put32(dex, method_ids + i * 8 + 4, ids[i].name);
    }
    const bool strings_first = random.Chance(50);
    const auto put_strings = [&] {
        for (std::size_t i = 0; i < strings.size(); ++i) {
            Put32(dex, string_ids + i * 4, static_cast<std::uint32_t>(dex.size()));
            AddUleb(dex, Units(strings[i]));
            dex.insert(dex.end(), strings[i].begin(), strings[i].end());
            dex.push_back(0);
        }
    };
    if (strings_first) {
        put_strings();
    }
    for (std::size_t i = 0; i < classes.size(); ++i) {
        const Class& made = classes[i];
        Put32(dex, class_defs + i * 32, IndexOf(types, made.descriptor));
        if (!made.has_data) {
            continue;
        }
        Put32(dex, class_defs + i * 32 + 24, static_cast<std::uint32_t>(dex.size()));
        AddUleb(dex, made.static_fields);
        AddUleb(dex, made.instance_fields);
        AddUleb(dex, static_cast<std::uint32_t>(made.direct.size()));
        AddUleb(dex, static_cast<std::uint32_t>(made.virtuals.size()));
        for (std::uint32_t j = 0; j < made.static_fields + made.instance_fields; ++j) {
            AddUleb(dex, random.Below(300));
            AddUleb(dex, random.Below(0x5000));
        }
        const auto put_methods = [&](const std::vector<Method>& methods, const std::vector<std::uint32_t>& index) {
            std::uint32_t before = 0;
            for (std::size_t j = 0; j < methods.size(); ++j) {
                AddUleb(dex, index[j] - before);
                before = index[j];
                AddUleb(dex, (methods[j].native ? 0x100u : 0u) | random.Below(0x100) | (random.Chance(20) ? 0x10000u : 0u));
                AddUleb(dex, methods[j].native ? 0 : random.Below(100000));
            }
        };
        put_methods(made.direct, direct[i]);
        put_methods(made.virtuals, virtuals[i]);
    }
    if (!strings_first) {
        put_strings();
    }
    return dex;
}

}  // namespace dex
