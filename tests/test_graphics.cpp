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
    // Delete all placements: with no placements left the images are
    // unreferenced and released as well.
    feedApc(parser, "Ga=d,d=A");
    CHECK(parser.placements().empty());
    CHECK(parser.imageCount() == 0);
    CHECK(parser.imageBytes() == 0);

    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=8", pixel));
    // Tolerant form without d=: id present deletes that image.
    feedApc(parser, "Ga=d,i=8");
    CHECK(parser.image(8) == nullptr);
    CHECK(parser.placements().empty());

    // Delete placement for an image, leaving the image unreferenced: the
    // placement-only delete releases it too.
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=9", pixel));
    feedApc(parser, "Ga=d,d=p,i=9");
    CHECK(parser.placements().empty());
    CHECK(parser.image(9) == nullptr);

    // Delete everything.
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=10", pixel));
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

void testClearReleasesUnreferencedImages() {
    GraphicsParser parser;
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=30", pixel));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().size() == 1);

    // Clearing placements leaves no references, so the image bytes go too.
    parser.clearPlacements();
    CHECK(parser.placements().empty());
    CHECK(parser.imageCount() == 0);
    CHECK(parser.imageBytes() == 0);
    CHECK(parser.image(30) == nullptr);

    // A transmit-only image is unreferenced; scrollback/clear hooks reclaim
    // it without touching a placed image.
    feedApc(parser, kittySequence("a=t,f=32,s=1,v=1,i=31", pixel));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().empty());
    parser.releaseUnreferencedImages();
    CHECK(parser.imageCount() == 0);
    CHECK(parser.imageBytes() == 0);

    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=32", pixel));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.placements().size() == 1);
    parser.releaseUnreferencedImages();
    CHECK(parser.imageCount() == 1);
    CHECK(parser.image(32) != nullptr);

    parser.reset();
    CHECK(parser.imageCount() == 0);
    CHECK(parser.imageBytes() == 0);
    CHECK(parser.placements().empty());
}

void testLimits() {
    GraphicsLimits limits;
    limits.maxDimension = 32;
    limits.maxSourceDimension = 32;
    limits.maxTotalBytes = 64;  // exactly one 4x4 RGBA image
    limits.maxImages = 2;
    limits.maxPlacements = 2;
    GraphicsParser parser(limits);

    // Source-dimension cap: 33 columns in the raster attributes.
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

    // A second image evicts the old LRU image (and its placement) to fit.
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};
    feedApc(parser, kittySequence("a=T,f=32,s=1,v=1,i=40", pixel));
    CHECK(parser.imageCount() == 1);
    CHECK(parser.imageBytes() == 4);
    CHECK(parser.image(40) != nullptr);
    CHECK(parser.placements().size() == 1);  // only the kitty placement
    if (!parser.placements().empty()) {
        CHECK(parser.placements()[0].imageId == 40);
    }

    // Image-count cap with a roomy byte budget: the oldest image is evicted.
    GraphicsLimits countLimits;
    countLimits.maxImages = 2;
    GraphicsParser counted(countLimits);
    feedApc(counted, kittySequence("a=t,f=32,s=1,v=1,i=1", pixel));
    feedApc(counted, kittySequence("a=t,f=32,s=1,v=1,i=2", pixel));
    feedApc(counted, kittySequence("a=t,f=32,s=1,v=1,i=3", pixel));
    CHECK(counted.imageCount() == 2);
    CHECK(counted.image(1) == nullptr);
    CHECK(counted.image(2) != nullptr);
    CHECK(counted.image(3) != nullptr);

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
    // Evicting a placement does not delete its image on its own.
    CHECK(placed.image(1) != nullptr);
}

// Per-pane LRU: over budget evicts the least recently used image, removes
// its placements, and a lookup refreshes recency.
void testBudgetLruEvictsOldest() {
    GraphicsLimits limits;
    limits.maxDimension = 16;
    limits.maxSourceDimension = 16;
    limits.maxSourceBytes = 4096;
    limits.maxTotalBytes = 48;  // three 2x2 RGBA images
    limits.maxImages = 3;
    GraphicsParser parser(limits);
    parser.setCellSize(4, 8);

    const std::vector<uint8_t> block(16, 0x7F);
    for (uint32_t id = 1; id <= 3; ++id) {
        feedApc(parser, kittySequence("a=T,f=32,s=2,v=2,i=" +
                                          std::to_string(id),
                                      block));
    }
    CHECK(parser.imageCount() == 3);
    CHECK(parser.imageBytes() == 48);
    CHECK(parser.placements().size() == 3);

    // Fourth image exceeds the byte cap: image 1 is oldest and goes along
    // with its placement.
    feedApc(parser, kittySequence("a=T,f=32,s=2,v=2,i=4", block));
    CHECK(parser.imageCount() == 3);
    CHECK(parser.imageBytes() == 48);
    CHECK(parser.image(1) == nullptr);
    CHECK(parser.image(2) != nullptr);
    CHECK(parser.image(3) != nullptr);
    CHECK(parser.image(4) != nullptr);
    CHECK(parser.placements().size() == 3);
    for (const GraphicPlacement& placement : parser.placements()) {
        CHECK(placement.imageId != 1);
    }

    // Touch image 2, then add image 5: image 3 is now the least recently used.
    CHECK(parser.image(2) != nullptr);
    feedApc(parser, kittySequence("a=T,f=32,s=2,v=2,i=5", block));
    CHECK(parser.image(3) == nullptr);
    CHECK(parser.image(2) != nullptr);
    CHECK(parser.image(4) != nullptr);
    CHECK(parser.image(5) != nullptr);
    CHECK(parser.imageBytes() == 48);
    for (const GraphicPlacement& placement : parser.placements()) {
        CHECK(placement.imageId != 3);
    }
}

// Shared budget across panes: crossing the process-wide bound evicts the
// globally least recently used image, even from another parser, and cleans
// its placements.
void testGlobalImageBudgetEvictsAcrossPanes() {
    GraphicsBudget budget(GraphicsBudgetLimits{24, 4});
    GraphicsLimits limits;
    limits.maxDimension = 16;
    limits.maxSourceDimension = 16;
    limits.maxSourceBytes = 4096;
    limits.maxTotalBytes = 64;
    limits.maxImages = 4;
    GraphicsParser a(limits, &budget);
    GraphicsParser b(limits, &budget);
    a.setCellSize(4, 8);
    b.setCellSize(4, 8);

    const std::vector<uint8_t> block16(16, 0x40);
    const std::vector<uint8_t> block4(4, 0x80);
    feedApc(a, kittySequence("a=T,f=32,s=2,v=2,i=1", block16));
    feedApc(b, kittySequence("a=T,f=32,s=2,v=2,i=2", block16));
    CHECK(budget.usedBytes() == 16);
    CHECK(budget.imageCount() == 1);
    CHECK(a.imageCount() == 0);
    CHECK(a.placements().empty());
    CHECK(b.imageCount() == 1);
    CHECK(b.image(2) != nullptr);

    feedApc(a, kittySequence("a=T,f=32,s=1,v=1,i=3", block4));
    feedApc(b, kittySequence("a=T,f=32,s=1,v=1,i=4", block4));
    CHECK(budget.usedBytes() == 24);
    CHECK(budget.imageCount() == 3);

    // Over the global byte cap: the oldest remaining image (id 2 in b) is
    // evicted together with b's placement.
    feedApc(a, kittySequence("a=T,f=32,s=1,v=1,i=5", block4));
    CHECK(budget.usedBytes() == 12);
    CHECK(budget.imageCount() == 3);
    CHECK(b.image(2) == nullptr);
    CHECK(b.placements().size() == 1);
    if (!b.placements().empty()) {
        CHECK(b.placements()[0].imageId == 4);
    }
    CHECK(a.image(3) != nullptr);
    CHECK(a.image(5) != nullptr);
    CHECK(b.image(4) != nullptr);
}

// Kitty decoding resizes to the target display cell extent before storage.
void testKittyDownscalesToDisplayTarget() {
    GraphicsParser parser;
    parser.setCellSize(2, 2);
    parser.setCursor(0, 0);

    // 4x4 RGBA source displayed in one 2x2-cell box = 2x2 pixels. Each source
    // pixel has a unique colour so the nearest-neighbour resample is visible.
    std::vector<uint8_t> pixels;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            pixels.push_back(static_cast<uint8_t>(x * 60));
            pixels.push_back(static_cast<uint8_t>(y * 60));
            pixels.push_back(20);
            pixels.push_back(255);
        }
    }
    feedApc(parser,
            kittySequence("a=T,f=32,s=4,v=4,i=80,c=1,r=1", pixels));
    CHECK(parser.imageCount() == 1);
    const GraphicImage* image = parser.image(80);
    CHECK(image != nullptr);
    if (image) {
        CHECK(image->width == 2);
        CHECK(image->height == 2);
        CHECK(image->rgba.size() == 16);
        // Sampled source pixels (1,1), (3,1), (1,3), (3,3).
        checkPixel(*image, 0, 0, 60, 60, 20, 255);
        checkPixel(*image, 1, 0, 180, 60, 20, 255);
        checkPixel(*image, 0, 1, 60, 180, 20, 255);
        checkPixel(*image, 1, 1, 180, 180, 20, 255);
    }
    CHECK(parser.placements().size() == 1);
    if (!parser.placements().empty()) {
        CHECK(parser.placements()[0].cols == 1);
        CHECK(parser.placements()[0].rows == 1);
    }

    // Without c=/r= the display extent is derived from the source, but the
    // stored edge cap still downscales it uniformly.
    GraphicsLimits limits;
    limits.maxDimension = 2;
    limits.maxSourceDimension = 16;
    limits.maxSourceBytes = 4096;
    limits.maxTotalBytes = 64;
    GraphicsParser capped(limits);
    capped.setCellSize(2, 2);
    feedApc(capped, kittySequence("a=T,f=32,s=4,v=4,i=81", pixels));
    const GraphicImage* scaled = capped.image(81);
    CHECK(scaled != nullptr);
    if (scaled) {
        CHECK(scaled->width == 2);
        CHECK(scaled->height == 2);
        checkPixel(*scaled, 0, 0, 60, 60, 20, 255);
        checkPixel(*scaled, 1, 1, 180, 180, 20, 255);
    }
    // Downscaling storage does not shrink the default cell footprint: the
    // 4x4 source still occupies ceil(4/2) x ceil(4/2) = 2x2 cells.
    CHECK(capped.placements().size() == 1);
    if (!capped.placements().empty()) {
        CHECK(capped.placements()[0].cols == 2);
        CHECK(capped.placements()[0].rows == 2);
    }

    // RGB (f=24) shrinks the same way and gets an opaque alpha.
    std::vector<uint8_t> rgb;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            rgb.push_back(static_cast<uint8_t>(x * 50));
            rgb.push_back(static_cast<uint8_t>(y * 50));
            rgb.push_back(10);
        }
    }
    GraphicsParser rgbParser;
    rgbParser.setCellSize(2, 2);
    feedApc(rgbParser,
            kittySequence("a=T,f=24,s=4,v=4,i=82,c=1,r=1", rgb));
    const GraphicImage* rgbImage = rgbParser.image(82);
    CHECK(rgbImage != nullptr);
    if (rgbImage) {
        CHECK(rgbImage->width == 2);
        CHECK(rgbImage->height == 2);
        checkPixel(*rgbImage, 1, 1, 150, 150, 10, 255);
    }
}

// Sixel raster attributes drive the source extent; oversized payloads shrink
// to the edge cap and still paint the right pixels.
void testSixelDownscalesToTarget() {
    GraphicsLimits limits;
    limits.maxDimension = 4;
    limits.maxSourceDimension = 16;
    limits.maxSourceBytes = 4096;
    limits.maxTotalBytes = 1024;
    limits.maxImages = 4;
    GraphicsParser parser(limits);
    parser.setCellSize(4, 16);

    // 8x2 source, all red (B sets bits 0 and 1), shrunk uniformly to 4x1;
    // the placement still derives its footprint from the 8x2 source.
    feedDcs(parser, "q", "#1;2;100;0;0\"1;1;8;2!8B");
    CHECK(parser.imageCount() == 1);
    const GraphicImage* image = parser.image(1);
    CHECK(image != nullptr);
    if (image) {
        CHECK(image->width == 4);
        CHECK(image->height == 1);
        CHECK(image->rgba.size() == 16);
        for (int x = 0; x < 4; ++x) {
            checkPixel(*image, x, 0, 255, 0, 0, 255);
        }
    }
    CHECK(parser.placements().size() == 1);
    if (!parser.placements().empty()) {
        CHECK(parser.placements()[0].cols == 2);
        CHECK(parser.placements()[0].rows == 1);
    }
}

// Explicit source bounds: kitty and sixel reject headers beyond the source
// dimension/byte caps before decoding, while images under the cap shrink.
void testSourceCaps() {
    GraphicsLimits limits;
    limits.maxDimension = 4;
    limits.maxSourceDimension = 8;
    limits.maxSourceBytes = 128;
    limits.maxTotalBytes = 1024;
    limits.maxImages = 8;
    GraphicsParser parser(limits);
    parser.setCellSize(4, 8);

    const std::vector<uint8_t> oversized(200, 0x11);
    // Declared source edge 9 > maxSourceDimension 8.
    feedApc(parser, kittySequence("a=T,f=32,s=9,v=1,i=1", oversized));
    CHECK(parser.imageCount() == 0);

    // 8x8 RGBA source = 256 bytes > maxSourceBytes 128.
    const std::vector<uint8_t> big(256, 0x22);
    feedApc(parser, kittySequence("a=T,f=32,s=8,v=8,i=2", big));
    CHECK(parser.imageCount() == 0);

    // 8x4 RGBA = 128 bytes exactly at cap, shrunk 4x2.
    const std::vector<uint8_t> atCap(128, 0x33);
    feedApc(parser, kittySequence("a=T,f=32,s=8,v=4,i=3", atCap));
    CHECK(parser.imageCount() == 1);
    const GraphicImage* scaled = parser.image(3);
    CHECK(scaled != nullptr);
    if (scaled) {
        CHECK(scaled->width == 4);
        CHECK(scaled->height == 2);
    }

    // Sixel source beyond the dimension cap.
    feedDcs(parser, "q", "#1;2;255;0;0\"1;1;9;1#1B");
    CHECK(parser.imageCount() == 1);
    // Sixel 8x8 RGBA source = 256 > maxSourceBytes 128.
    feedDcs(parser, "q", "#1;2;255;0;0\"1;1;8;8#1B");
    CHECK(parser.imageCount() == 1);
    // Sixel 8x4 = 128 bytes at cap shrinks to 4x2.
    feedDcs(parser, "q", "#1;2;255;0;0\"1;1;8;4#1B");
    CHECK(parser.imageCount() == 2);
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
    testClearReleasesUnreferencedImages();
    testLimits();
    testBudgetLruEvictsOldest();
    testGlobalImageBudgetEvictsAcrossPanes();
    testKittyDownscalesToDisplayTarget();
    testSixelDownscalesToTarget();
    testSourceCaps();
    testRevision();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all graphics tests passed\n");
    return EXIT_SUCCESS;
}
