// `footprint_of`: the RAM a value occupies, walked through reflection. Every check allocates something of a known size and requires the walk to
// report it the way the allocator sizes it (`Memory::good_size`), including through reflected structs, bases, containers and smart pointers.

#include <Reflection/Reflection.hpp>

#include <cstdio>
#include <array>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            (void)std::fprintf(stderr, "FootprintTest: %s\n", description);
            ++failures;
        }
    }

    namespace Memory = SFT::Foundation::Memory;
    using SFT::Foundation::usize;
    using SFT::Foundation::UString;
    using SFT::Reflection::Footprint;
    using SFT::Reflection::footprint_of;

    struct Plain {
        int a = 0;
        float b = 0;
    };

    struct Mesh {
        std::vector<float> vertices;
        std::string name;
        UString label;
    };

    struct Part {
        std::vector<std::string> tags;
        int id = 0;
    };

    struct Node {
        Part part;
        std::optional<std::vector<int>> extra;
        std::unique_ptr<Mesh> mesh;
    };

    struct Base {
        std::vector<int> base_data;
    };

    struct Derived : Base {
        std::vector<int> derived_data;
    };

    /// A type the walk cannot look into, except by being told.
    struct Told {
        [[nodiscard]] usize owned_heap_bytes() const noexcept { return 4096; }
    };

    struct Unknown {
        std::vector<int> hidden;
        Unknown() = default;
        Unknown(const Unknown &) = default;
    };

    [[nodiscard]] usize block(usize bytes) { return Memory::good_size(bytes); }

} // namespace

SFT_REFLECT_TYPE(Mesh, "test.footprint.mesh");
SFT_REFLECT_FIELD(vertices);
SFT_REFLECT_FIELD(name);
SFT_REFLECT_FIELD(label);
SFT_REFLECT_END();

SFT_REFLECT_TYPE(Part, "test.footprint.part");
SFT_REFLECT_FIELD(tags);
SFT_REFLECT_FIELD(id);
SFT_REFLECT_END();

SFT_REFLECT_TYPE(Node, "test.footprint.node");
SFT_REFLECT_FIELD(part);
SFT_REFLECT_FIELD(extra);
SFT_REFLECT_FIELD(mesh);
SFT_REFLECT_END();

SFT_REFLECT_TYPE(Base, "test.footprint.base");
SFT_REFLECT_FIELD(base_data);
SFT_REFLECT_END();

SFT_REFLECT_TYPE_WITH_BASE(Derived, "test.footprint.derived", Base);
SFT_REFLECT_FIELD(derived_data);
SFT_REFLECT_END();

int main() {
    // Trivial data owns nothing.
    {
        const Footprint plain = footprint_of(Plain{});
        check(plain.inline_bytes == sizeof(Plain) && plain.heap_bytes == 0 && plain.exact(), "a plain struct is its sizeof");
    }

    // Strings: the small-string buffer is inside the object, a long string's buffer is a heap block.
    {
        const std::string small = "hi";
        check(footprint_of(small).heap_bytes == 0, "a short std::string owns no heap");
        const std::string large(1000, 'x');
        check(footprint_of(large).heap_bytes == block(large.capacity() + 1), "a long std::string owns its buffer");
        check(footprint_of(large).inline_bytes == sizeof(std::string), "the string object itself is counted inline");
        const UString text{std::string(500, 'y')};
        check(footprint_of(text).heap_bytes == text.owned_heap_bytes() && text.owned_heap_bytes() >= 500, "a long UString reports its heap buffer");
        check(footprint_of(UString{"short"}).heap_bytes == 0, "a short UString lives inline");
    }

    // Vectors count capacity, not size, and what the elements own.
    {
        std::vector<int> numbers;
        numbers.reserve(1000);
        numbers.push_back(1);
        check(footprint_of(numbers).heap_bytes == block(1000 * sizeof(int)), "a vector counts its capacity");
        std::vector<std::string> names;
        names.reserve(4);
        names.emplace_back(std::string(300, 'a'));
        names.emplace_back("b");
        const usize expected = block(4 * sizeof(std::string)) + block(names[0].capacity() + 1);
        check(footprint_of(names).heap_bytes == expected, "a vector of strings adds the strings' buffers");
        check(footprint_of(std::vector<bool>(1000)).heap_bytes >= 125, "a bit vector is packed");
    }

    // Reflected structs: every field, nested reflected types, optionals and owned pointers.
    {
        Mesh mesh;
        mesh.vertices.reserve(256);
        mesh.name = std::string(200, 'n');
        mesh.label = UString{std::string(100, 'l')};
        const usize expected = block(256 * sizeof(float)) + block(mesh.name.capacity() + 1) + mesh.label.owned_heap_bytes();
        const Footprint footprint = footprint_of(mesh);
        check(footprint.inline_bytes == sizeof(Mesh), "a reflected struct is its sizeof inline");
        check(footprint.heap_bytes == expected && footprint.exact(), "a reflected struct adds up its fields");

        Node node;
        node.part.tags = {std::string(100, 't')};
        node.extra = std::vector<int>(64);
        node.mesh = std::make_unique<Mesh>();
        node.mesh->vertices.resize(10);
        const usize node_expected = block(node.part.tags.capacity() * sizeof(std::string)) + block(node.part.tags[0].capacity() + 1) +
                                    block(node.extra->capacity() * sizeof(int)) + block(sizeof(Mesh)) + block(node.mesh->vertices.capacity() * sizeof(float));
        check(footprint_of(node).heap_bytes == node_expected, "nested reflected fields, an optional and a unique_ptr are all followed");
        node.mesh.reset();
        node.extra.reset();
        check(footprint_of(node).heap_bytes == block(node.part.tags.capacity() * sizeof(std::string)) + block(node.part.tags[0].capacity() + 1),
              "an empty optional and a null pointer own nothing");
    }

    // Bases are walked too.
    {
        Derived derived;
        derived.base_data.reserve(100);
        derived.derived_data.reserve(50);
        check(footprint_of(derived).heap_bytes == block(100 * sizeof(int)) + block(50 * sizeof(int)), "a derived type counts its base's fields");
    }

    // Shared ownership is counted once.
    {
        auto shared = std::make_shared<std::vector<int>>(100);
        std::vector<std::shared_ptr<std::vector<int>>> holders{shared, shared, shared};
        const usize once = block(sizeof(std::vector<int>) + 3 * sizeof(void *)) + block(shared->capacity() * sizeof(int));
        check(footprint_of(holders).heap_bytes == block(holders.capacity() * sizeof(holders[0])) + once, "an object three pointers share is counted once");
    }

    // Associative containers and lists are estimated from node layout: at least the payload, bounded above by a generous node.
    {
        std::map<int, std::string> ordered;
        std::unordered_map<int, int> hashed;
        std::list<int> list;
        std::deque<int> deque;
        for (int i = 0; i < 1000; ++i) {
            ordered[i] = "x";
            hashed[i] = i;
            list.push_back(i);
            deque.push_back(i);
        }
        const usize ordered_heap = footprint_of(ordered).heap_bytes;
        check(ordered_heap >= 1000 * sizeof(std::pair<const int, std::string>) && ordered_heap <= 1000 * (sizeof(std::pair<const int, std::string>) + 64), "a map's nodes are estimated");
        const usize hashed_heap = footprint_of(hashed).heap_bytes;
        check(hashed_heap >= 1000 * 2 * sizeof(int) + hashed.bucket_count() * sizeof(void *), "a hash map's nodes and buckets are estimated");
        check(footprint_of(list).heap_bytes >= 1000 * (sizeof(int) + 16), "a list pays two links per node");
        check(footprint_of(deque).heap_bytes >= 1000 * sizeof(int), "a deque holds at least its elements");
    }

    // Variants, tuples and arrays.
    {
        std::variant<int, std::string> held = std::string(400, 'v');
        check(footprint_of(held).heap_bytes == block(std::get<std::string>(held).capacity() + 1), "a variant measures its active alternative");
        std::variant<int, std::string> number = 3;
        check(footprint_of(number).heap_bytes == 0, "a variant holding an int owns nothing");
        const std::pair<std::string, std::vector<int>> pair{std::string(300, 'p'), std::vector<int>(10)};
        check(footprint_of(pair).heap_bytes == block(pair.first.capacity() + 1) + block(pair.second.capacity() * sizeof(int)), "a pair adds both halves");
        std::array<std::string, 2> strings{std::string(100, 'a'), std::string(100, 'b')};
        check(footprint_of(strings).heap_bytes == 2 * block(strings[0].capacity() + 1), "an array adds its elements' heap");
    }

    // What the walk cannot see: reported, never silently dropped.
    {
        check(footprint_of(Told{}).heap_bytes == 4096 && footprint_of(Told{}).exact(), "a type can report its own heap");
        const Footprint unknown = footprint_of(Unknown{});
        check(unknown.heap_bytes == 0 && unknown.opaque_values == 1 && !unknown.exact(), "an unreflected class is opaque and says so");
        std::vector<Unknown> many(3);
        check(footprint_of(many).opaque_values == 3, "every opaque value in a container is counted");
        int target = 5;
        int *pointer = &target;
        check(footprint_of(pointer).heap_bytes == 0 && footprint_of(pointer).exact(), "a raw pointer owns nothing");
    }

    // The runtime path: the registered TypeInfo measures an object it only knows by type.
    {
        auto &registry = SFT::Reflection::TypeRegistry::instance();
        const SFT::Reflection::TypeInfo &info = registry.type<Mesh>();
        check(info.footprint != nullptr, "make_type_info installs a footprint function");
        Mesh mesh;
        mesh.vertices.reserve(512);
        const Footprint typed = footprint_of(mesh);
        const Footprint erased = footprint_of(info, &mesh);
        check(erased.inline_bytes == typed.inline_bytes && erased.heap_bytes == typed.heap_bytes, "measuring through TypeInfo gives the same answer");
        const Footprint missing = footprint_of(info, nullptr);
        check(missing.inline_bytes == info.size && missing.opaque_values == 1, "no object means the type's size, marked opaque");
    }

    return failures == 0 ? 0 : 1;
}
