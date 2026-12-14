// Standalone Read document accuracy measurement. No rendering or capture.
#include "accuracy_ocr.hpp"

int main(int argc, char **argv)
{
    using namespace okuread::bench;
    constexpr Size input_magic = 0x3141524f;  // ORA1
    constexpr Size output_magic = 0x3253524f; // ORS2
    return run_ocr(argc, argv, input_magic, output_magic, [](Size index, const Image &, const Snapshot &result, Size) {
        const auto &[update, curved] = result;
        const auto &document = update.document.value();
        const std::array<Size, 7> record{index, update.recognized, update.uncertain, update.document_words,
                                         update.document_lines, curved, static_cast<Size>(document.size())};
        write_pipe(record.data(), sizeof(record));
        write_pipe(document.data(), record.back() * 2);
    });
}
