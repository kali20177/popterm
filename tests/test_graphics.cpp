// Kitty/sixel decoding: base64 payloads, control keys, chunking, sixel
// raster/palette/repeat, placement math and the memory/size caps. The parser is
// SDL-free, so no window or renderer is created.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "term/Graphics.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

std::string base64Encode(const std::vector<uint8_t>& bytes) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const uint32_t group = (static_cast<uint32_t>(bytes[i]) << 16) |
                               (static_cast<uint32_t>(bytes[i + 1]) << 8) |
                               static_cast<uint32_t>(bytes[i + 2]);
        out.push_back(kTable[(group >> 18) & 0x3F]);
        out.push_back(kTable[(group >> 12) & 0x3F]);
        out.push_back(kTable[(group >> 6) & 0x3F]);
        out.push_back(kTable[group & 0x3F]);
    }
    const size_t remaining = bytes.size() - i;
    if (remaining == 1) {
        const uint32_t group = static_cast<uint32_t>(bytes[i]) << 16;
        out.push_back(kTable[(group >> 18) & 0x3F]);
        out.push_back(kTable[(group >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (remaining == 2) {
        const uint32_t group = (static_cast<uint32_t>(bytes[i]) << 16) |
                               (static_cast<uint32_t>(bytes[i + 1]) << 8);
        out.push_back(kTable[(group >> 18) & 0x3F]);
        out.push_back(kTable[(group >> 12) & 0x3F]);
        out.push_back(kTable[(group >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string kittySequence(std::string_view control,
                          const std::vector<uint8_t>& pixels) {
    std::string out = "G";
    out.append(control);
    out.push_back(';');
    out += base64Encode(pixels);
    return out;
}

void feedApc(GraphicsParser& parser, std::string_view payload) {
    parser.feedApc(payload, true, true);
}

void feedDcs(GraphicsParser& parser, std::string_view command,
             std::string_view payload) {
    parser.feedDcs(
        command,
        GraphicStringFragment{payload.data(), payload.size(), true, true});
}

void checkPixel(const GraphicImage& image, int x, int y, uint8_t r, uint8_t g,
                uint8_t b, uint8_t a) {
    if (x < 0 || y < 0 || x >= image.width || y >= image.height) {
        std::fprintf(stderr, "checkPixel: (%d,%d) outside %dx%d\n", x, y,
                     image.width, image.height);
        ++gFailures;
        return;
    }
    const uint8_t* pixel =
        &image.rgba[(static_cast<size_t>(y) * static_cast<size_t>(image.width) +
                     static_cast<size_t>(x)) *
                    4u];
    if (pixel[0] != r || pixel[1] != g || pixel[2] != b || pixel[3] != a) {
        std::fprintf(stderr,
                     "checkPixel(%d,%d): expected %u,%u,%u,%u got "
                     "%u,%u,%u,%u\n",
                     x, y, r, g, b, a, pixel[0], pixel[1], pixel[2], pixel[3]);
        ++gFailures;
    }
}

void testKittyRgb() {
    GraphicsParser parser;
    parser.setCellSize(4, 8);
    parser.setCursor(2, 3);

    const std::vector<uint8_t> pixels = {255, 0, 0, 0, 255, 0};
    // Split the APC into two fragments, as libvterm does across write() calls.
    const std::string sequence =
        kittySequence("f=24,s=2,v=1,i=7", pixels);
    parser.feedApc(std::string_view(sequence).substr(0, 12), true, false);
    CHECK(parser.imageCount() == 0);
    parser.feedApc(std::string_view(sequence).substr(12), false, true);

    CHECK(parser.imageCount() == 1);
    const GraphicImage* image = parser.image(7);
    CHECK(image != nullptr);
    if (!image) return;
    CHECK(image->id == 7);
    CHECK(image->width == 2);
    CHECK(image->height == 1);
    CHECK(image->rgba.size() == 8);
    checkPixel(*image, 0, 0, 255, 0, 0, 255);
    checkPixel(*image, 1, 0, 0, 255, 0, 255);
    // Action defaults to transmit-only: nothing is displayed.
    CHECK(parser.placements().empty());
}

// A fragmented APC keeps accumulating while initial is false.
void testApcFragmentsAccumulate() {
    GraphicsParser parser;
    const std::vector<uint8_t> pixels = {1, 2, 3, 255};
    const std::string sequence =
        kittySequence("a=t,f=32,s=1,v=1,i=62", pixels);

    parser.feedApc(std::string_view(sequence).substr(0, 10), true, false);
    parser.feedApc(std::string_view(sequence).substr(10, 10), false, false);
    CHECK(parser.imageCount() == 0);
    parser.feedApc(std::string_view(sequence).substr(20), false, true);

    CHECK(parser.imageCount() == 1);
    CHECK(parser.image(62) != nullptr);
}

// CAN/SUB or a stray ESC aborts an APC without a final fragment. The next APC
// arrives with initial=true, and its parser must drop the abandoned prefix
// instead of decoding stale+new as one kitty sequence.
void testApcAbortedPrefixIsDropped() {
    GraphicsParser parser;
    parser.setCellSize(8, 16);
    const std::vector<uint8_t> pixels = {9, 8, 7, 255};

    parser.feedApc("Gf=32,s=1,v=1,i=60;AAAA", true, false);
    CHECK(parser.imageCount() == 0);

    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=61", pixels));

    CHECK(parser.imageCount() == 1);
    CHECK(parser.image(60) == nullptr);
    CHECK(parser.image(61) != nullptr);
    CHECK(parser.placements().size() == 1);
    if (!parser.placements().empty()) {
        CHECK(parser.placements()[0].imageId == 61);
    }
}

void testKittyRgbaAndPlacement() {
    GraphicsParser parser;
    parser.setCellSize(4, 8);
    parser.setCursor(3, 5);

    const std::vector<uint8_t> pixels = {1, 2, 3, 4, 5, 6, 7, 8,
                                         9, 10, 11, 12, 13, 14, 15, 16};
    feedApc(parser, kittySequence("a=T,f=32,s=2,v=2,i=9,c=3,r=2,z=4", pixels));

    CHECK(parser.imageCount() == 1);
    const GraphicImage* image = parser.image(9);
    CHECK(image != nullptr);
    if (!image) return;
    CHECK(image->width == 2);
    CHECK(image->height == 2);
    checkPixel(*image, 0, 0, 1, 2, 3, 4);
    checkPixel(*image, 1, 1, 13, 14, 15, 16);

    CHECK(parser.placements().size() == 1);
    const GraphicPlacement& placement = parser.placements()[0];
    CHECK(placement.valid);
    CHECK(placement.imageId == 9);
    CHECK(placement.x == 3);
    CHECK(placement.y == 5);
    CHECK(placement.cols == 3);
    CHECK(placement.rows == 2);
    CHECK(placement.z == 4);

    // Without c=/r= the display size is derived from the pixel size and the
    // cell metrics: ceil(3/4) = 1 column, ceil(10/8) = 2 rows.
    parser.setCursor(0, 0);
    const std::vector<uint8_t> tall(3 * 10 * 3, 40);
    feedApc(parser, kittySequence("a=T,f=24,s=3,v=10,i=10", tall));
    CHECK(parser.placements().size() == 2);
    const GraphicPlacement& derived = parser.placements()[1];
    CHECK(derived.imageId == 10);
    CHECK(derived.cols == 1);
    CHECK(derived.rows == 2);
}

void testKittyChunked() {
    GraphicsParser parser;
    parser.setCellSize(8, 16);

    const std::vector<uint8_t> pixels = {10, 20, 30, 255, 40, 50, 60, 255,
                                         70, 80, 90, 255, 100, 110, 120, 255};
    const std::string encoded = base64Encode(pixels);
    const std::string first =
        "Gf=32,s=2,v=2,i=11,a=T,m=1;" + encoded.substr(0, 5);
    const std::string second = "Gm=1;" + encoded.substr(5, 6);
    const std::string third = "Gm=0;" + encoded.substr(11);

    parser.feedApc(first, true, true);
    CHECK(parser.imageCount() == 0);
    parser.feedApc(second, true, true);
    CHECK(parser.imageCount() == 0);
    parser.feedApc(third, true, true);

    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().size() == 1);
    const GraphicImage* image = parser.image(11);
    CHECK(image != nullptr);
    if (!image) return;
    CHECK(image->width == 2);
    CHECK(image->height == 2);
    checkPixel(*image, 0, 0, 10, 20, 30, 255);
    checkPixel(*image, 1, 1, 100, 110, 120, 255);
}

void testKittyDelete() {
    GraphicsParser parser;
    parser.setCellSize(8, 16);
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};

    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=5", pixel));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().size() == 1);

    // Delete one image (and its placements).
    feedApc(parser, "Ga=d,d=i,i=5");
    CHECK(parser.imageCount() == 0);
    CHECK(parser.placements().empty());

    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=6", pixel));
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=7", pixel));
    CHECK(parser.placements().size() == 2);
    // Delete all placements, keep the image data.
    feedApc(parser, "Ga=d,d=A");
    CHECK(parser.placements().empty());
    CHECK(parser.imageCount() == 2);
    CHECK(parser.image(6) != nullptr);

    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=8", pixel));
    // Tolerant form without d=: id present deletes that image.
    feedApc(parser, "Ga=d,i=8");
    CHECK(parser.image(8) == nullptr);
    CHECK(parser.placements().empty());

    // Delete everything.
    feedApc(parser, "Ga=d,d=a");
    CHECK(parser.imageCount() == 0);
    CHECK(parser.imageBytes() == 0);
}

void testKittyRejects() {
    GraphicsParser parser;
    const std::vector<uint8_t> rgb = {1, 2, 3};

    // PNG payloads need an image decoder this project does not link.
    feedApc(parser, kittySequence("f=100,s=1,v=1,i=1", rgb));
    CHECK(parser.imageCount() == 0);
    // File transmission.
    feedApc(parser, kittySequence("f=24,t=f,s=1,v=1,i=2", rgb));
    CHECK(parser.imageCount() == 0);
    // zlib compression.
    feedApc(parser, kittySequence("f=24,o=z,s=1,v=1,i=3", rgb));
    CHECK(parser.imageCount() == 0);
    // Unsupported pixel format.
    feedApc(parser, kittySequence("f=8,s=1,v=1,i=4", rgb));
    CHECK(parser.imageCount() == 0);
    // Malformed base64.
    feedApc(parser, "Gf=24,s=1,v=1,i=5;****");
    CHECK(parser.imageCount() == 0);
    // Payload length does not match width*height*channels.
    feedApc(parser, kittySequence("f=24,s=1,v=2,i=6", rgb));
    CHECK(parser.imageCount() == 0);
    // Missing dimensions.
    feedApc(parser, kittySequence("f=24,i=7", rgb));
    CHECK(parser.imageCount() == 0);
    // Zero dimension.
    feedApc(parser, kittySequence("f=24,s=0,v=1,i=8", rgb));
    CHECK(parser.imageCount() == 0);
    // Unsupported action.
    feedApc(parser, "Ga=p,i=9");
    CHECK(parser.imageCount() == 0);
    CHECK(parser.placements().empty());
    // Query is ignored without producing an image or a reply.
    feedApc(parser, "Ga=q,i=10");
    CHECK(parser.imageCount() == 0);
    // Non-kitty APC payloads are ignored.
    feedApc(parser, "not-a-kitty-payload");
    CHECK(parser.imageCount() == 0);

    // An unknown key is ignored rather than rejecting the image.
    const std::vector<uint8_t> grey = {9, 9, 9};
    feedApc(parser, kittySequence("f=24,s=1,v=1,i=11,X=3", grey));
    CHECK(parser.imageCount() == 1);
}

// The declared dimensions fix the expected decoded size. A payload far over
// that size must be rejected once the first extra byte is decoded, without
// expanding the hostile payload into a full-size buffer; either way no image
// is stored.
void testKittyRejectsOversizedPayload() {
    GraphicsParser parser;
    // 1x1 RGBA expects 4 bytes; this decodes to 256 KiB.
    const std::vector<uint8_t> oversized(256u * 1024u, 0x5A);
    feedApc(parser, kittySequence("f=32,s=1,v=1,i=71", oversized));
    CHECK(parser.imageCount() == 0);
    CHECK(parser.image(71) == nullptr);
    CHECK(parser.imageBytes() == 0);
    CHECK(parser.placements().empty());

    // A correctly sized payload for the same header still decodes.
    const std::vector<uint8_t> exact = {1, 2, 3, 4};
    feedApc(parser, kittySequence("f=32,s=1,v=1,i=72", exact));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.image(72) != nullptr);
    CHECK(parser.imageBytes() == 4);
}

void testKittyReplace() {
    GraphicsParser parser;
    const std::vector<uint8_t> red = {255, 0, 0, 255};
    const std::vector<uint8_t> blue = {0, 0, 255, 255};

    feedApc(parser, kittySequence("a=t,f=32,s=1,v=1,i=20", red));
    const GraphicImage* first = parser.image(20);
    CHECK(first != nullptr);
    if (!first) return;
    const uint64_t serial = first->serial;

    feedApc(parser, kittySequence("a=t,f=32,s=1,v=1,i=20", blue));
    CHECK(parser.imageCount() == 1);
    const GraphicImage* second = parser.image(20);
    CHECK(second != nullptr);
    if (!second) return;
    CHECK(second->serial != serial);
    checkPixel(*second, 0, 0, 0, 0, 255, 255);
    CHECK(parser.imageBytes() == 4);
}

void testSixelBasic() {
    GraphicsParser parser;
    parser.setCellSize(8, 16);
    parser.setCursor(1, 2);

    // 2x6 image: column 0 fully red, column 1 the top three pixels red, with a
    // transparent background.
    feedDcs(parser, "q",
            "#1;2;100;0;0#1\"1;1;2;6?~F");

    CHECK(parser.imageCount() == 1);
    const GraphicImage* image = parser.image(1);
    CHECK(image != nullptr);
    if (!image) return;
    CHECK(image->width == 2);
    CHECK(image->height == 6);
    for (int y = 0; y < 6; ++y) checkPixel(*image, 0, y, 255, 0, 0, 255);
    checkPixel(*image, 1, 0, 255, 0, 0, 255);
    checkPixel(*image, 1, 2, 255, 0, 0, 255);
    checkPixel(*image, 1, 3, 0, 0, 0, 0);
    checkPixel(*image, 1, 5, 0, 0, 0, 0);

    CHECK(parser.placements().size() == 1);
    const GraphicPlacement& placement = parser.placements()[0];
    CHECK(placement.x == 1);
    CHECK(placement.y == 2);
    CHECK(placement.cols == 1);  // ceil(2/8)
    CHECK(placement.rows == 1);  // ceil(6/16)
}

// ESC P q ESC \ (an empty DCS string, possibly whitespace) is a support probe,
// not malformed image data: no image, no revision bump and no warning.
void testSixelEmptyPayloadIsIgnored() {
    GraphicsParser parser;
    const uint64_t before = parser.revision();
    feedDcs(parser, "q", "");
    feedDcs(parser, "q", " \r\n\t");
    CHECK(parser.imageCount() == 0);
    CHECK(parser.placements().empty());
    CHECK(parser.revision() == before);

    // A non-empty payload with the same command still parses.
    feedDcs(parser, "q", "#1;2;100;0;0#1\"1;1;2;6~F");
    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().size() == 1);
}

void testSixelBackgroundModes() {
    // No '?' and DCS P2 = 0: untouched pixels use colour register 0 (black).
    {
        GraphicsParser parser;
        feedDcs(parser, "0;0;0q", "#1;2;100;0;0#1\"1;1;2;6~F");
        const GraphicImage* image = parser.image(1);
        CHECK(image != nullptr);
        if (image) {
            checkPixel(*image, 1, 5, 0, 0, 0, 255);
        }
    }
    // DCS P2 = 1 selects transparency without the '?' marker.
    {
        GraphicsParser parser;
        feedDcs(parser, "0;1;0q", "#1;2;100;0;0#1\"1;1;2;6~F");
        const GraphicImage* image = parser.image(1);
        CHECK(image != nullptr);
        if (image) {
            checkPixel(*image, 1, 5, 0, 0, 0, 0);
        }
    }
}

void testSixelRepeatLineAndCarriageReturn() {
    GraphicsParser parser;
    // !3~ draws three full-height columns; '-' starts the next sixel band.
    feedDcs(parser, "q", "#1;2;0;0;100!3~-!2~");
    const GraphicImage* image = parser.image(1);
    CHECK(image != nullptr);
    if (!image) return;
    CHECK(image->width == 3);
    CHECK(image->height == 12);
    checkPixel(*image, 2, 0, 0, 0, 255, 255);
    checkPixel(*image, 1, 11, 0, 0, 255, 255);

    // '$' returns to column 0, so the second colour overwrites the first.
    GraphicsParser overwrite;
    feedDcs(overwrite, "q",
            "#1;2;100;0;0#1~$#2;2;0;100;0#2~");
    const GraphicImage* second = overwrite.image(1);
    CHECK(second != nullptr);
    if (second) {
        CHECK(second->width == 1);
        CHECK(second->height == 6);
        checkPixel(*second, 0, 0, 0, 255, 0, 255);
    }
}

void testSixelPlacementMath() {
    GraphicsParser parser;
    parser.setCellSize(4, 8);
    parser.setCursor(2, 5);
    // Raster attributes declare 10x20 even though the payload paints one
    // column; the declared size drives the cell extent.
    feedDcs(parser, "q", "#1;2;255;255;255\"1;1;10;20#1~");
    const GraphicImage* image = parser.image(1);
    CHECK(image != nullptr);
    if (image) {
        CHECK(image->width == 10);
        CHECK(image->height == 20);
    }
    CHECK(parser.placements().size() == 1);
    const GraphicPlacement& placement = parser.placements()[0];
    CHECK(placement.x == 2);
    CHECK(placement.y == 5);
    CHECK(placement.cols == 3);  // ceil(10/4)
    CHECK(placement.rows == 3);  // ceil(20/8)
}

void testDcsFragments() {
    GraphicsParser parser;
    const std::string payload = "#1;2;100;0;0#1\"1;1;1;6~";
    const std::string first = payload.substr(0, 9);
    const std::string second = payload.substr(9);
    parser.feedDcs("q", GraphicStringFragment{first.data(), first.size(), true,
                                              false});
    CHECK(parser.imageCount() == 0);
    parser.feedDcs("q", GraphicStringFragment{second.data(), second.size(),
                                              false, true});
    CHECK(parser.imageCount() == 1);
    const GraphicImage* image = parser.image(1);
    CHECK(image != nullptr);
    if (image) {
        CHECK(image->width == 1);
        CHECK(image->height == 6);
        checkPixel(*image, 0, 5, 255, 0, 0, 255);
    }
}

void testClearKeepsImages() {
    GraphicsParser parser;
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=30", pixel));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().size() == 1);

    parser.clearPlacements();
    CHECK(parser.placements().empty());
    CHECK(parser.imageCount() == 1);
    CHECK(parser.image(30) != nullptr);

    parser.reset();
    CHECK(parser.imageCount() == 0);
    CHECK(parser.imageBytes() == 0);
    CHECK(parser.placements().empty());
}

void testLimits() {
    GraphicsLimits limits;
    limits.maxDimension = 32;
    limits.maxTotalBytes = 64;  // exactly one 4x4 RGBA image
    limits.maxImages = 2;
    limits.maxPlacements = 2;
    GraphicsParser parser(limits);

    // Dimension cap: 33 columns in the raster attributes.
    feedDcs(parser, "q", "#1;2;255;255;255\"1;1;33;1#1~");
    CHECK(parser.imageCount() == 0);

    // Byte cap: 5x4 RGBA = 80 bytes > 64. 'N' is sixel value 15, which sets
    // exactly four vertical bits and matches the declared raster height.
    feedDcs(parser, "q", "#1;2;255;255;255\"1;1;5;4#1N");
    CHECK(parser.imageCount() == 0);

    // 4x4 fits exactly.
    feedDcs(parser, "q", "#1;2;255;255;255\"1;1;4;4#1N");
    CHECK(parser.imageCount() == 1);
    CHECK(parser.imageBytes() == 64);

    // A second image no longer fits, and its placement is not added either.
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=40", pixel));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().size() == 1);  // only the sixel placement

    // Image-count cap with a roomy byte budget.
    GraphicsLimits countLimits;
    countLimits.maxImages = 2;
    GraphicsParser counted(countLimits);
    feedApc(counted, kittySequence("a=t,f=32,s=1,v=1,i=1", pixel));
    feedApc(counted, kittySequence("a=t,f=32,s=1,v=1,i=2", pixel));
    feedApc(counted, kittySequence("a=t,f=32,s=1,v=1,i=3", pixel));
    CHECK(counted.imageCount() == 2);
    CHECK(counted.image(3) == nullptr);

    // Placement cap: the oldest placement is evicted.
    GraphicsLimits placementLimits;
    placementLimits.maxPlacements = 2;
    GraphicsParser placed(placementLimits);
    feedApc(placed, kittySequence("a=T,f=32,s=1,v=1,i=1", pixel));
    feedApc(placed, kittySequence("a=T,f=32,s=1,v=1,i=2", pixel));
    feedApc(placed, kittySequence("a=T,f=32,s=1,v=1,i=3", pixel));
    CHECK(placed.placements().size() == 2);
    CHECK(placed.placements()[0].imageId == 2);
    CHECK(placed.placements()[1].imageId == 3);
    // Evicting a placement does not delete its image.
    CHECK(placed.image(1) != nullptr);
}

void testRevision() {
    GraphicsParser parser;
    const uint64_t start = parser.revision();
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=50", pixel));
    CHECK(parser.revision() > start);
    const uint64_t afterImage = parser.revision();
    parser.clearPlacements();
    CHECK(parser.revision() > afterImage);
}

}  // namespace

int main() {
    testKittyRgb();
    testApcFragmentsAccumulate();
    testApcAbortedPrefixIsDropped();
    testKittyRgbaAndPlacement();
    testKittyChunked();
    testKittyDelete();
    testKittyRejects();
    testKittyRejectsOversizedPayload();
    testKittyReplace();
    testSixelBasic();
    testSixelEmptyPayloadIsIgnored();
    testSixelBackgroundModes();
    testSixelRepeatLineAndCarriageReturn();
    testSixelPlacementMath();
    testDcsFragments();
    testClearKeepsImages();
    testLimits();
    testRevision();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all graphics tests passed\n");
    return EXIT_SUCCESS;
}
