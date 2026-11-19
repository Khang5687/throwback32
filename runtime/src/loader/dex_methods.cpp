// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/dex_methods.h"

#include <cstring>
#include <string_view>

namespace armbat {
namespace {

constexpr std::uint32_t kAccNative = 0x0100;
constexpr std::uint32_t kNoIndex = 0xffffffffu;

// Bounds-checked reads over one dex image. Every accessor answers false
// instead of reading past the end, so a damaged or unexpected file only makes
// the lookup come back empty.
class DexReader {
public:
    explicit DexReader(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {}

    bool U2(std::size_t offset, std::uint32_t* out) const {
        if (offset > bytes_.size() || bytes_.size() - offset < 2) {
            return false;
        }
        *out = static_cast<std::uint32_t>(bytes_[offset]) |
               (static_cast<std::uint32_t>(bytes_[offset + 1]) << 8);
        return true;
    }

    bool U4(std::size_t offset, std::uint32_t* out) const {
        if (offset > bytes_.size() || bytes_.size() - offset < 4) {
            return false;
        }
        std::memcpy(out, bytes_.data() + offset, 4);  // dex is little-endian, so is the host
        return true;
    }

    bool Uleb(std::size_t* offset, std::uint32_t* out) const {
        std::uint32_t value = 0;
        for (int shift = 0; shift < 35; shift += 7) {
            if (*offset >= bytes_.size()) {
                return false;
            }
            const std::uint8_t byte = bytes_[(*offset)++];
            value |= static_cast<std::uint32_t>(byte & 0x7f) << shift;
            if ((byte & 0x80) == 0) {
                *out = value;
                return true;
            }
        }
        return false;
    }

    // string_ids[index]: a ULEB128 UTF-16 length, then NUL-terminated MUTF-8.
    bool String(std::uint32_t index, std::string_view* out) const {
        std::uint32_t data = 0;
        if (index >= string_count_ || !U4(string_ids_ + std::size_t{index} * 4, &data)) {
            return false;
        }
        std::size_t cursor = data;
        std::uint32_t utf16_length = 0;
        if (!Uleb(&cursor, &utf16_length) || cursor >= bytes_.size()) {
            return false;
        }
        const void* end = std::memchr(bytes_.data() + cursor, 0, bytes_.size() - cursor);
        if (end == nullptr) {
            return false;
        }
        *out = std::string_view(reinterpret_cast<const char*>(bytes_.data() + cursor),
                                static_cast<const std::uint8_t*>(end) - bytes_.data() - cursor);
        return true;
    }

    bool Type(std::uint32_t index, std::string_view* out) const {
        std::uint32_t name = 0;
        return index < type_count_ && U4(type_ids_ + std::size_t{index} * 4, &name) &&
               String(name, out);
    }

    bool Open() {
        if (bytes_.size() < 0x70 || std::memcmp(bytes_.data(), "dex\n", 4) != 0) {
            return false;
        }
        return U4(0x38, &string_count_) && U4(0x3c, &string_ids_) && U4(0x40, &type_count_) &&
               U4(0x44, &type_ids_) && U4(0x48, &proto_count_) && U4(0x4c, &proto_ids_) &&
               U4(0x58, &method_count_) && U4(0x5c, &method_ids_) && U4(0x60, &class_count_) &&
               U4(0x64, &class_defs_);
    }

    // The class_data_off of the class_def whose type is `descriptor`, or 0.
    std::uint32_t ClassData(std::string_view descriptor) const {
        for (std::uint32_t i = 0; i < class_count_; ++i) {
            const std::size_t def = class_defs_ + std::size_t{i} * 32;
            std::uint32_t type = 0;
            std::string_view name;
            if (!U4(def, &type)) {
                return 0;
            }
            if (Type(type, &name) && name == descriptor) {
                std::uint32_t data = 0;
                return U4(def + 24, &data) ? data : 0;
            }
        }
        return 0;
    }

    // method_ids[index] -> name, and the JNI signature built from its proto.
    bool Method(std::uint32_t index, std::string_view* name, std::string* signature) const {
        const std::size_t item = method_ids_ + std::size_t{index} * 8;
        std::uint32_t proto = 0;
        std::uint32_t name_index = 0;
        if (index >= method_count_ || !U2(item + 2, &proto) || !U4(item + 4, &name_index) ||
            !String(name_index, name) || proto >= proto_count_) {
            return false;
        }
        const std::size_t proto_item = proto_ids_ + std::size_t{proto} * 12;
        std::uint32_t return_type = 0;
        std::uint32_t parameters = 0;
        std::string_view text;
        if (!U4(proto_item + 4, &return_type) || !U4(proto_item + 8, &parameters)) {
            return false;
        }
        *signature = "(";
        if (parameters != 0) {
            std::uint32_t count = 0;
            if (!U4(parameters, &count)) {
                return false;
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                std::uint32_t type = 0;
                if (!U2(parameters + 4 + std::size_t{i} * 2, &type) || !Type(type, &text)) {
                    return false;
                }
                signature->append(text);
            }
        }
        if (!Type(return_type, &text)) {
            return false;
        }
        *signature += ')';
        signature->append(text);
        return true;
    }

private:
    const std::vector<std::uint8_t>& bytes_;
    std::uint32_t string_count_ = 0, string_ids_ = 0;
    std::uint32_t type_count_ = 0, type_ids_ = 0;
    std::uint32_t proto_count_ = 0, proto_ids_ = 0;
    std::uint32_t method_count_ = 0, method_ids_ = 0;
    std::uint32_t class_count_ = 0, class_defs_ = 0;
};

}  // namespace

std::vector<std::string> DexNativeSignatures(const std::vector<std::uint8_t>& dex,
                                             const std::string& descriptor,
                                             const std::string& name) {
    std::vector<std::string> found;
    DexReader reader(dex);
    if (!reader.Open()) {
        return found;
    }
    std::size_t cursor = reader.ClassData(descriptor);
    if (cursor == 0) {
        return found;
    }
    // class_data_item: four ULEB128 counts, the fields (index delta, flags),
    // then direct and virtual methods (index delta, flags, code offset). The
    // index delta restarts at the first method of each of the two lists.
    std::uint32_t counts[4] = {};
    for (std::uint32_t& count : counts) {
        if (!reader.Uleb(&cursor, &count)) {
            return found;
        }
    }
    std::uint32_t skip = 0;
    for (std::uint32_t i = 0; i < counts[0] + counts[1]; ++i) {
        if (!reader.Uleb(&cursor, &skip) || !reader.Uleb(&cursor, &skip)) {
            return found;
        }
    }
    for (int list = 2; list < 4; ++list) {
        std::uint32_t method = kNoIndex;
        for (std::uint32_t i = 0; i < counts[list]; ++i) {
            std::uint32_t delta = 0;
            std::uint32_t flags = 0;
            std::uint32_t code = 0;
            if (!reader.Uleb(&cursor, &delta) || !reader.Uleb(&cursor, &flags) ||
                !reader.Uleb(&cursor, &code)) {
                return found;
            }
            method = method == kNoIndex ? delta : method + delta;
            if ((flags & kAccNative) == 0) {
                continue;
            }
            std::string_view method_name;
            std::string signature;
            if (reader.Method(method, &method_name, &signature) && method_name == name) {
                found.push_back(std::move(signature));
            }
        }
    }
    return found;
}

}  // namespace armbat
