#ifdef EMSCRIPTEN

#include <emscripten/bind.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <new>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <IGESCAFControl_Reader.hxx>
#include <Message_ProgressRange.hxx>
#include <NCollection_IndexedDataMap.hxx>
#include <NCollection_Sequence.hxx>
#include <Poly_Triangulation.hxx>
#include <Quantity_Color.hxx>
#include <RWGltf_CafWriter.hxx>
#include <RWMesh_NameFormat.hxx>
#include <StlAPI_Writer.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPControl_Reader.hxx>
#include <NCollection_DataMap.hxx>
#include <TCollection_AsciiString.hxx>
#include <TDF_ChildIterator.hxx>
#include <TDF_Label.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <UnitsMethods_LengthUnit.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_ColorType.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>

// GLB node name format (RWMesh_NameFormat value, default 3 = InstanceOrProduct).
static int g_nodeNameFormat = 3;

// Result codes returned to JavaScript (0 == success).
enum ConvertResult
{
    ConvertResult_Ok             = 0,
    ConvertResult_ReadFailed     = 1,
    ConvertResult_TransferFailed = 2,
    ConvertResult_EmptyShape     = 3,
    ConvertResult_WriteFailed    = 4,
    ConvertResult_Exception      = 5,
    ConvertResult_InvalidInput   = 6,
    //! The GLB was written successfully, but the thumbnail pass failed.
    ConvertResult_ThumbnailFailed = 7,
    //! A stage could not allocate memory (wasm heap exhausted).
    ConvertResult_TooLarge = 8
};

// ---------------------------------------------------------------------------
// Document import / meshing / GLB export
// ---------------------------------------------------------------------------

static Handle (TDocStd_Document) CreateXcafDocument ()
{
    Handle (TDocStd_Document) document = new TDocStd_Document ("XmlXCAF");
    // Same document setup as the importer: internal length unit is millimetre,
    // so the STEP/IGES reader normalises the model to millimetres and the
    // deflection passed by the caller is a millimetre value.
    XCAFDoc_DocumentTool::SetLengthUnit (document, 1.0, UnitsMethods_LengthUnit_Millimeter);
    return document;
}

static int MeshDocument (const Handle (TDocStd_Document)& document, double deflectionMm)
{
    Handle (XCAFDoc_ShapeTool) shapeTool = XCAFDoc_DocumentTool::ShapeTool (document->Main ());
    if (shapeTool.IsNull ()) {
        return ConvertResult_EmptyShape;
    }

    NCollection_Sequence<TDF_Label> freeShapes;
    shapeTool->GetFreeShapes (freeShapes);
    if (freeShapes.IsEmpty ()) {
        return ConvertResult_EmptyShape;
    }

    bool hasShape = false;
    for (int labelIndex = 1; labelIndex <= freeShapes.Length (); labelIndex++) {
        TopoDS_Shape shape = shapeTool->GetShape (freeShapes.Value (labelIndex));
        if (shape.IsNull ()) {
            continue;
        }
        hasShape = true;
        // Absolute millimetre deflection, 0.5 rad angular deflection.  The last
        // flag only affects the multithreaded OSD_Parallel path, which runs
        // sequentially in this single-threaded wasm build.
        BRepMesh_IncrementalMesh mesher (shape, deflectionMm, false, 0.5, true);
        (void) mesher.IsDone ();
    }

    return hasShape ? ConvertResult_Ok : ConvertResult_EmptyShape;
}

static int BuildDocumentFromStep (const uint8_t* bytes, int len, double deflectionMm,
                                  Handle (TDocStd_Document)& document)
{
    document = CreateXcafDocument ();

    STEPCAFControl_Reader reader;
    reader.SetColorMode (true);
    reader.SetNameMode (true);
    reader.SetLayerMode (true);
    reader.SetMatMode (true);

    std::istringstream inputStream (std::string (reinterpret_cast<const char*> (bytes), static_cast<size_t> (len)));
    IFSelect_ReturnStatus readStatus = reader.ChangeReader ().ReadStream ("input.step", inputStream);
    if (readStatus != IFSelect_RetDone) {
        return ConvertResult_ReadFailed;
    }
    if (!reader.Transfer (document)) {
        return ConvertResult_TransferFailed;
    }
    return MeshDocument (document, deflectionMm);
}

static int BuildDocumentFromIges (const uint8_t* bytes, int len, double deflectionMm,
                                  Handle (TDocStd_Document)& document)
{
    // IGESCAFControl_Reader has no ReadStream, so the bytes are written to a
    // temporary MEMFS file and read back through the regular reader.
    const char* dummyFileName = "/tmp/occt-convert-input.igs";
    {
        std::ofstream dummyFile (dummyFileName, std::ios::binary | std::ios::trunc);
        if (!dummyFile.is_open ()) {
            return ConvertResult_ReadFailed;
        }
        dummyFile.write (reinterpret_cast<const char*> (bytes), static_cast<std::streamsize> (len));
        if (!dummyFile.good ()) {
            return ConvertResult_ReadFailed;
        }
    }

    document = CreateXcafDocument ();

    IGESCAFControl_Reader reader;
    reader.SetColorMode (true);
    reader.SetNameMode (true);
    reader.SetLayerMode (true);

    IFSelect_ReturnStatus readStatus = reader.ReadFile (dummyFileName);
    std::remove (dummyFileName);
    if (readStatus != IFSelect_RetDone) {
        return ConvertResult_ReadFailed;
    }
    if (!reader.Transfer (document)) {
        return ConvertResult_TransferFailed;
    }
    return MeshDocument (document, deflectionMm);
}

static int WriteDocumentToGlb (const Handle (TDocStd_Document)& document, const char* outPath)
{
    RWGltf_CafWriter writer (TCollection_AsciiString (outPath), true);
    // Merge per-face primitives into one primitive per material: the viewer builds
    // edge overlays per primitive, so fewer primitives is dramatically cheaper.
    writer.SetMergeFaces (true);
    // Instance name when available, product name otherwise (OCCT default, set
    // explicitly so the behaviour is documented).
    writer.SetNodeNameFormat (static_cast<RWMesh_NameFormat> (g_nodeNameFormat));
    NCollection_IndexedDataMap<TCollection_AsciiString, TCollection_AsciiString> fileInfo;
    fileInfo.Add (TCollection_AsciiString ("generator"),
                  TCollection_AsciiString ("occt-convert-js (OCCT 8.0.2)"));
    if (!writer.Perform (document, fileInfo, Message_ProgressRange ())) {
        return ConvertResult_WriteFailed;
    }
    return ConvertResult_Ok;
}

// ---------------------------------------------------------------------------
// STL export (parity with the Python CAD worker, which emits GLB + STL)
// ---------------------------------------------------------------------------

static TopoDS_Shape BuildFreeShapesCompound (const Handle (TDocStd_Document)& document)
{
    Handle (XCAFDoc_ShapeTool) shapeTool = XCAFDoc_DocumentTool::ShapeTool (document->Main ());
    if (shapeTool.IsNull ()) {
        return TopoDS_Shape ();
    }
    NCollection_Sequence<TDF_Label> freeShapes;
    shapeTool->GetFreeShapes (freeShapes);
    if (freeShapes.IsEmpty ()) {
        return TopoDS_Shape ();
    }

    TopoDS_Compound compound;
    BRep_Builder builder;
    builder.MakeCompound (compound);
    bool hasShape = false;
    for (int labelIndex = 1; labelIndex <= freeShapes.Length (); labelIndex++) {
        const TopoDS_Shape shape = shapeTool->GetShape (freeShapes.Value (labelIndex));
        if (shape.IsNull ()) {
            continue;
        }
        builder.Add (compound, shape);
        hasShape = true;
    }
    return hasShape ? compound : TopoDS_Shape ();
}

// The document shapes were already tessellated at deflectionMm by MeshDocument();
// StlAPI_Writer reuses that triangulation (it does not re-mesh).
static int WriteDocumentToStl (const Handle (TDocStd_Document)& document, const char* outPath, bool binary)
{
    const TopoDS_Shape compound = BuildFreeShapesCompound (document);
    if (compound.IsNull ()) {
        return ConvertResult_EmptyShape;
    }
    StlAPI_Writer writer;
    writer.ASCIIMode () = !binary;
    if (!writer.Write (compound, outPath, Message_ProgressRange ())) {
        return ConvertResult_WriteFailed;
    }
    return ConvertResult_Ok;
}

// ---------------------------------------------------------------------------
// XCAF colour lookup (same fallback order as the importer/GLB writer)
// ---------------------------------------------------------------------------

static bool GetLabelColorNoRef (const TDF_Label& label, Quantity_Color& color)
{
    static const XCAFDoc_ColorType colorTypes[] = {
        XCAFDoc_ColorSurf,
        XCAFDoc_ColorCurv,
        XCAFDoc_ColorGen
    };
    for (XCAFDoc_ColorType colorType : colorTypes) {
        if (XCAFDoc_ColorTool::GetColor (label, colorType, color)) {
            return true;
        }
    }
    return false;
}

static bool GetLabelColor (const TDF_Label& label, const Handle (XCAFDoc_ShapeTool)& shapeTool,
                           Quantity_Color& color)
{
    if (GetLabelColorNoRef (label, color)) {
        return true;
    }
    if (XCAFDoc_ShapeTool::IsReference (label)) {
        TDF_Label referredShape;
        if (shapeTool->GetReferredShape (label, referredShape)) {
            return GetLabelColor (referredShape, shapeTool, color);
        }
    }
    return false;
}

//! Hash map from XCAF-labelled sub-shapes (location and orientation stripped)
//! to their colour.  Built once per thumbnail: per-face XCAFDoc_ShapeTool::Search
//! is expensive for located assembly sub-shapes (it falls back to linear scans),
//! so the hot triangle loop only does a hash lookup.
typedef NCollection_DataMap<TopoDS_Shape, Quantity_Color, TopTools_ShapeMapHasher> ShapeColorMap;

static TopoDS_Shape ShapeColorKey (const TopoDS_Shape& shape)
{
    TopoDS_Shape key = shape;
    key.Location (TopLoc_Location ());
    key.Orientation (TopAbs_FORWARD);
    return key;
}

static void CollectLabelColors (const TDF_Label& label, const Handle (XCAFDoc_ShapeTool)& shapeTool,
                                ShapeColorMap& colorMap)
{
    Quantity_Color color;
    if (GetLabelColorNoRef (label, color)) {
        const TopoDS_Shape shape = shapeTool->GetShape (label);
        if (!shape.IsNull ()) {
            const TopoDS_Shape key = ShapeColorKey (shape);
            if (!colorMap.IsBound (key)) {
                colorMap.Bind (key, color);
            }
        }
    }
    for (TDF_ChildIterator childIt (label); childIt.More (); childIt.Next ()) {
        CollectLabelColors (childIt.Value (), shapeTool, colorMap);
    }
}

static bool LookupShapeColor (const TopoDS_Shape& shape, const ShapeColorMap& colorMap,
                              Quantity_Color& color)
{
    return colorMap.Find (ShapeColorKey (shape), color);
}

// ---------------------------------------------------------------------------
// CPU rasteriser: fixed isometric orthographic view, z-buffer, flat Lambert
// shading with a headlight and ambient fill, per-face XCAF colours, 2x2
// supersampling, PNG output via stb_image_write (MEMFS).
// ---------------------------------------------------------------------------

namespace
{

// Phase timings of the last thumbnail pass (diagnostics only).
static double g_thumbLabelColorMs = 0.0;
static double g_thumbCountMs = 0.0;
static double g_thumbFillMs = 0.0;
static double g_thumbRasterMs = 0.0;
static double g_thumbPngMs = 0.0;

struct ThumbViewAxes
{
    double Right[3];
    double Up[3];
    double Dir[3]; // points from the model towards the camera
};

// Fixed isometric view direction (1, -1, 0.8) with world up +Z.
static ThumbViewAxes ComputeViewAxes ()
{
    ThumbViewAxes axes;
    double dx = 1.0;
    double dy = -1.0;
    double dz = 0.8;
    double len = std::sqrt (dx * dx + dy * dy + dz * dz);
    dx /= len;
    dy /= len;
    dz /= len;

    // right = normalize(cross(worldUp, dir)), worldUp = (0, 0, 1)
    double rx = -dy;
    double ry = dx;
    double rz = 0.0;
    double rlen = std::sqrt (rx * rx + ry * ry + rz * rz);
    rx /= rlen;
    ry /= rlen;
    rz /= rlen;

    // up = cross(dir, right)
    double ux = dy * rz - dz * ry;
    double uy = dz * rx - dx * rz;
    double uz = dx * ry - dy * rx;

    axes.Right[0] = rx;
    axes.Right[1] = ry;
    axes.Right[2] = rz;
    axes.Up[0] = ux;
    axes.Up[1] = uy;
    axes.Up[2] = uz;
    axes.Dir[0] = dx;
    axes.Dir[1] = dy;
    axes.Dir[2] = dz;
    return axes;
}

static const ThumbViewAxes& GetViewAxes ()
{
    static const ThumbViewAxes axes = ComputeViewAxes ();
    return axes;
}

struct ThumbTriangleCollector
{
    std::vector<float> Vertices; // 9 floats per triangle: (x, y, depth) * 3 in view space
    std::vector<unsigned char> Colors; // 3 bytes per triangle (sRGB base colour)
    std::vector<float> NodeScratch;
    double MinX = 1.0e300;
    double MaxX = -1.0e300;
    double MinY = 1.0e300;
    double MaxY = -1.0e300;
};

//! OCCT 8 stores Quantity_Color components as linear RGB; PNG wants sRGB.
static double LinearToSrgb (double value)
{
    if (value <= 0.0) {
        return 0.0;
    }
    if (value >= 1.0) {
        return 1.0;
    }
    return (value <= 0.0031308) ? (12.92 * value)
                                : (1.055 * std::pow (value, 1.0 / 2.4) - 0.055);
}

//! Converts a linear [0..1] component to an 8-bit sRGB value.
static unsigned char LinearToSrgbByte (double value)
{
    if (value <= 0.0) {
        return 0;
    }
    if (value >= 1.0) {
        return 255;
    }
    return static_cast<unsigned char> (LinearToSrgb (value) * 255.0 + 0.5);
}

//! Stores a linear component as an 8-bit linear value (the rasteriser applies
//! shading in linear space and converts to sRGB only for PNG output).
static unsigned char ToLinearByte (double value)
{
    if (value <= 0.0) {
        return 0;
    }
    if (value >= 1.0) {
        return 255;
    }
    return static_cast<unsigned char> (value * 255.0 + 0.5);
}
//! 12-bit lookup table linear -> 8-bit sRGB (avoids pow() per triangle).
static const unsigned char* GetSrgbTable ()
{
    static unsigned char table[4096];
    static bool initialized = false;
    if (!initialized) {
        for (int index = 0; index < 4096; index++) {
            table[index] = static_cast<unsigned char> (LinearToSrgb (index / 4095.0) * 255.0 + 0.5);
        }
        initialized = true;
    }
    return table;
}

static inline unsigned char LutSrgb (const unsigned char* table, double linearValue)
{
    int index = static_cast<int> (linearValue * 4095.0 + 0.5);
    if (index < 0) {
        index = 0;
    } else if (index > 4095) {
        index = 4095;
    }
    return table[index];
}

static void AppendFaceTriangles (const TopoDS_Face& face, const Quantity_Color& color,
                                 ThumbTriangleCollector& collector, size_t& triangleOffset)
{
    TopLoc_Location location;
    const Handle (Poly_Triangulation)& triangulation = BRep_Tool::Triangulation (face, location);
    if (triangulation.IsNull () || triangulation->NbNodes () < 3 || triangulation->NbTriangles () < 1) {
        return;
    }

    const ThumbViewAxes& axes = GetViewAxes ();
    const gp_Trsf transformation = location.Transformation ();
    const int nbNodes = triangulation->NbNodes ();

    collector.NodeScratch.resize (static_cast<size_t> (nbNodes) * 3);
    float* nodes = collector.NodeScratch.data ();

    for (int nodeIndex = 1; nodeIndex <= nbNodes; nodeIndex++) {
        gp_Pnt point = triangulation->Node (nodeIndex);
        point.Transform (transformation);
        const double px = point.X ();
        const double py = point.Y ();
        const double pz = point.Z ();
        float* node = nodes + static_cast<size_t> (nodeIndex - 1) * 3;
        node[0] = static_cast<float> (px * axes.Right[0] + py * axes.Right[1] + pz * axes.Right[2]);
        node[1] = static_cast<float> (px * axes.Up[0] + py * axes.Up[1] + pz * axes.Up[2]);
        node[2] = static_cast<float> (px * axes.Dir[0] + py * axes.Dir[1] + pz * axes.Dir[2]);
        if (node[0] < collector.MinX) collector.MinX = node[0];
        if (node[0] > collector.MaxX) collector.MaxX = node[0];
        if (node[1] < collector.MinY) collector.MinY = node[1];
        if (node[1] > collector.MaxY) collector.MaxY = node[1];
    }

    const unsigned char red = ToLinearByte (color.Red ());
    const unsigned char green = ToLinearByte (color.Green ());
    const unsigned char blue = ToLinearByte (color.Blue ());

    // The buffers are pre-allocated for the exact triangle count (pass 1), so
    // the hot loop only does pointer writes (no push_back / reallocation).
    float* outputVertices = collector.Vertices.data () + triangleOffset * 9;
    unsigned char* outputColors = collector.Colors.data () + triangleOffset * 3;

    for (int triangleIndex = 1; triangleIndex <= triangulation->NbTriangles (); triangleIndex++) {
        const Poly_Triangle& triangle = triangulation->Triangle (triangleIndex);
        int index0 = 0;
        int index1 = 0;
        int index2 = 0;
        triangle.Get (index0, index1, index2);
        if (index0 < 1 || index0 > nbNodes || index1 < 1 || index1 > nbNodes
            || index2 < 1 || index2 > nbNodes) {
            continue;
        }
        const float* node0 = nodes + static_cast<size_t> (index0 - 1) * 3;
        const float* node1 = nodes + static_cast<size_t> (index1 - 1) * 3;
        const float* node2 = nodes + static_cast<size_t> (index2 - 1) * 3;
        *outputVertices++ = node0[0];
        *outputVertices++ = node0[1];
        *outputVertices++ = node0[2];
        *outputVertices++ = node1[0];
        *outputVertices++ = node1[1];
        *outputVertices++ = node1[2];
        *outputVertices++ = node2[0];
        *outputVertices++ = node2[1];
        *outputVertices++ = node2[2];
        *outputColors++ = red;
        *outputColors++ = green;
        *outputColors++ = blue;
        triangleOffset++;
    }
}

static void PngWriteCallback (void* context, void* data, int size)
{
    std::vector<unsigned char>* buffer = static_cast<std::vector<unsigned char>*> (context);
    const unsigned char* bytes = static_cast<const unsigned char*> (data);
    buffer->insert (buffer->end (), bytes, bytes + size);
}

static bool WritePngFile (const char* path, int width, int height,
                          const std::vector<unsigned char>& rgb)
{
    std::vector<unsigned char> png;
    if (!stbi_write_png_to_func (&PngWriteCallback, &png, width, height, 3,
                                 rgb.data (), width * 3)) {
        return false;
    }
    std::ofstream output (path, std::ios::binary | std::ios::trunc);
    if (!output.is_open ()) {
        return false;
    }
    output.write (reinterpret_cast<const char*> (png.data ()),
                  static_cast<std::streamsize> (png.size ()));
    return output.good ();
}

//! Renders the XCAF document into an RGB image (opaque neutral background,
//! 2x supersampling) and writes it as a PNG.  Returns false on failure.
static bool RenderDocumentThumbnail (const Handle (TDocStd_Document)& document,
                                     const char* thumbPath, int outWidth, int outHeight)
{
    Handle (XCAFDoc_ShapeTool) shapeTool = XCAFDoc_DocumentTool::ShapeTool (document->Main ());
    if (shapeTool.IsNull ()) {
        return false;
    }

    NCollection_Sequence<TDF_Label> freeShapes;
    shapeTool->GetFreeShapes (freeShapes);
    if (freeShapes.IsEmpty ()) {
        return false;
    }

    g_thumbLabelColorMs = 0.0;
    g_thumbCountMs = 0.0;
    g_thumbFillMs = 0.0;
    g_thumbRasterMs = 0.0;
    g_thumbPngMs = 0.0;

    const Quantity_Color neutralGrey (0.72, 0.72, 0.72, Quantity_TOC_sRGB);

    // Pre-resolve all labelled sub-shape colours (cheap) so the triangle loop
    // only needs hash lookups.
    ShapeColorMap shapeColors;
    std::chrono::steady_clock::time_point phaseStart = std::chrono::steady_clock::now ();
    CollectLabelColors (shapeTool->Label (), shapeTool, shapeColors);
    g_thumbLabelColorMs = std::chrono::duration<double, std::milli> (
        std::chrono::steady_clock::now () - phaseStart).count ();

    // Yields every triangulated face with its resolved colour (per-face colour,
    // else per-solid colour, else free-shape colour, else neutral grey).
    auto forEachDocumentFace = [&] (auto&& onFace) {
        for (int labelIndex = 1; labelIndex <= freeShapes.Length (); labelIndex++) {
            const TDF_Label& freeShapeLabel = freeShapes.Value (labelIndex);
            const TopoDS_Shape freeShape = shapeTool->GetShape (freeShapeLabel);
            if (freeShape.IsNull ()) {
                continue;
            }

            Quantity_Color shapeColor;
            const bool hasShapeColor = GetLabelColor (freeShapeLabel, shapeTool, shapeColor);

            for (TopExp_Explorer solidExp (freeShape, TopAbs_SOLID); solidExp.More (); solidExp.Next ()) {
                const TopoDS_Shape& solid = solidExp.Current ();
                Quantity_Color solidColor;
                bool hasSolidColor = LookupShapeColor (solid, shapeColors, solidColor);
                if (!hasSolidColor && hasShapeColor) {
                    solidColor = shapeColor;
                    hasSolidColor = true;
                }
                for (TopExp_Explorer faceExp (solid, TopAbs_FACE); faceExp.More (); faceExp.Next ()) {
                    const TopoDS_Face& face = TopoDS::Face (faceExp.Current ());
                    Quantity_Color faceColor;
                    const bool hasFaceColor = LookupShapeColor (face, shapeColors, faceColor);
                    onFace (face, hasFaceColor ? faceColor : (hasSolidColor ? solidColor : neutralGrey));
                }
            }

            for (TopExp_Explorer faceExp (freeShape, TopAbs_FACE, TopAbs_SOLID); faceExp.More (); faceExp.Next ()) {
                const TopoDS_Face& face = TopoDS::Face (faceExp.Current ());
                Quantity_Color faceColor;
                const bool hasFaceColor = LookupShapeColor (face, shapeColors, faceColor);
                onFace (face, hasFaceColor ? faceColor : (hasShapeColor ? shapeColor : neutralGrey));
            }
        }
    };

    // Pass 1: count triangles so the vertex/colour buffers are allocated once.
    phaseStart = std::chrono::steady_clock::now ();
    size_t totalTriangles = 0;
    forEachDocumentFace ([&totalTriangles] (const TopoDS_Face& face, const Quantity_Color&) {
        TopLoc_Location location;
        const Handle (Poly_Triangulation)& triangulation = BRep_Tool::Triangulation (face, location);
        if (!triangulation.IsNull ()) {
            totalTriangles += static_cast<size_t> (triangulation->NbTriangles ());
        }
    });
    g_thumbCountMs = std::chrono::duration<double, std::milli> (
        std::chrono::steady_clock::now () - phaseStart).count ();
    if (totalTriangles == 0) {
        return false;
    }

    // Pass 2: transform nodes into view space and store the triangles.
    ThumbTriangleCollector collector;
    collector.Vertices.resize (totalTriangles * 9);
    collector.Colors.resize (totalTriangles * 3);
    phaseStart = std::chrono::steady_clock::now ();
    size_t triangleOffset = 0;
    forEachDocumentFace ([&] (const TopoDS_Face& face, const Quantity_Color& color) {
        AppendFaceTriangles (face, color, collector, triangleOffset);
    });
    g_thumbFillMs = std::chrono::duration<double, std::milli> (
        std::chrono::steady_clock::now () - phaseStart).count ();

    const size_t triangleCount = triangleOffset;
    if (triangleCount == 0) {
        return false;
    }

    // 2x2 supersampling for anti-aliasing, then box-downsample.
    const int supersample = 2;
    const long long renderWidth64 = static_cast<long long> (outWidth) * supersample;
    const long long renderHeight64 = static_cast<long long> (outHeight) * supersample;
    if (renderWidth64 <= 0 || renderHeight64 <= 0
        || renderWidth64 > 8192 || renderHeight64 > 8192) {
        return false;
    }
    const int renderWidth = static_cast<int> (renderWidth64);
    const int renderHeight = static_cast<int> (renderHeight64);

    // Frame the model with ~10% margin.
    const double margin = 0.10;
    const double spanX = std::max (collector.MaxX - collector.MinX, 1.0e-9);
    const double spanY = std::max (collector.MaxY - collector.MinY, 1.0e-9);
    const double scale = std::min ((renderWidth * (1.0 - 2.0 * margin)) / spanX,
                                   (renderHeight * (1.0 - 2.0 * margin)) / spanY);
    const double centerX = (collector.MinX + collector.MaxX) * 0.5;
    const double centerY = (collector.MinY + collector.MaxY) * 0.5;

    // Opaque light neutral background (#F3F4F6).
    const unsigned char backgroundRed = 0xF3;
    const unsigned char backgroundGreen = 0xF4;
    const unsigned char backgroundBlue = 0xF6;

    const size_t pixelCount = static_cast<size_t> (renderWidth) * static_cast<size_t> (renderHeight);
    std::vector<float> depthBuffer (pixelCount, -1.0e30f);
    std::vector<unsigned char> image (pixelCount * 3);
    for (size_t pixelIndex = 0; pixelIndex < pixelCount; pixelIndex++) {
        image[pixelIndex * 3 + 0] = backgroundRed;
        image[pixelIndex * 3 + 1] = backgroundGreen;
        image[pixelIndex * 3 + 2] = backgroundBlue;
    }

    const float ambient = 0.35f;
    const float fullRange = 1.0f - ambient;
    const float halfWidth = renderWidth * 0.5f;
    const float halfHeight = renderHeight * 0.5f;
    const float inverseScale = static_cast<float> (1.0 / scale);
    (void) inverseScale;

    const std::chrono::steady_clock::time_point rasterStart = std::chrono::steady_clock::now ();

    const float* triangleVertices = collector.Vertices.data ();
    const unsigned char* triangleColors = collector.Colors.data ();

    const unsigned char* srgbTable = GetSrgbTable ();

    for (size_t triangleIndex = 0; triangleIndex < triangleCount; triangleIndex++) {
        const float* vertex0 = triangleVertices + triangleIndex * 9;
        const float* vertex1 = vertex0 + 3;
        const float* vertex2 = vertex0 + 6;

        const float x0 = static_cast<float> ((vertex0[0] - centerX) * scale + halfWidth);
        const float y0 = static_cast<float> (halfHeight - (vertex0[1] - centerY) * scale);
        const float z0 = vertex0[2];
        const float x1 = static_cast<float> ((vertex1[0] - centerX) * scale + halfWidth);
        const float y1 = static_cast<float> (halfHeight - (vertex1[1] - centerY) * scale);
        const float z1 = vertex1[2];
        const float x2 = static_cast<float> ((vertex2[0] - centerX) * scale + halfWidth);
        const float y2 = static_cast<float> (halfHeight - (vertex2[1] - centerY) * scale);
        const float z2 = vertex2[2];

        int minPixelX = static_cast<int> (std::floor (std::min (x0, std::min (x1, x2))));
        int maxPixelX = static_cast<int> (std::ceil (std::max (x0, std::max (x1, x2))));
        int minPixelY = static_cast<int> (std::floor (std::min (y0, std::min (y1, y2))));
        int maxPixelY = static_cast<int> (std::ceil (std::max (y0, std::max (y1, y2))));
        if (minPixelX < 0) minPixelX = 0;
        if (minPixelY < 0) minPixelY = 0;
        if (maxPixelX > renderWidth - 1) maxPixelX = renderWidth - 1;
        if (maxPixelY > renderHeight - 1) maxPixelY = renderHeight - 1;
        if (minPixelX > maxPixelX || minPixelY > maxPixelY) {
            continue;
        }

        const float edge1x = x1 - x0;
        const float edge1y = y1 - y0;
        const float edge1z = z1 - z0;
        const float edge2x = x2 - x0;
        const float edge2y = y2 - y0;
        const float edge2z = z2 - z0;
        const float normalX = edge1y * edge2z - edge1z * edge2y;
        const float normalY = edge1z * edge2x - edge1x * edge2z;
        const float normalZ = edge1x * edge2y - edge1y * edge2x;
        const float normalLength = std::sqrt (normalX * normalX + normalY * normalY + normalZ * normalZ);
        if (normalLength < 1.0e-12f) {
            continue;
        }
        // Headlight from the camera direction (view depth axis), two-sided so
        // inconsistent face orientations do not produce black patches.
        const float diffuse = std::fabs (normalZ) / normalLength;
        float shade = ambient + fullRange * diffuse;
        if (shade > 1.0f) {
            shade = 1.0f;
        }

        const unsigned char* color = triangleColors + triangleIndex * 3;
        // Shade in linear space, then encode to sRGB through the LUT.
        const int red = LutSrgb (srgbTable, (color[0] / 255.0) * shade);
        const int green = LutSrgb (srgbTable, (color[1] / 255.0) * shade);
        const int blue = LutSrgb (srgbTable, (color[2] / 255.0) * shade);

        const float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
        if (std::fabs (area) < 1.0e-9f) {
            continue;
        }
        // Incremental edge functions / depth: the edge functions are affine in
        // screen space, so each pixel costs 3 compares + 1 depth compare.
        const float orientation = (area > 0.0f) ? 1.0f : -1.0f;
        const float inverseAbsArea = 1.0f / std::fabs (area);
        const float stepE0X = (y1 - y2) * orientation;
        const float stepE1X = (y2 - y0) * orientation;
        const float stepE2X = (y0 - y1) * orientation;
        const float stepE0Y = (x2 - x1) * orientation;
        const float stepE1Y = (x0 - x2) * orientation;
        const float stepE2Y = (x1 - x0) * orientation;
        const float sampleX = minPixelX + 0.5f;
        const float sampleY = minPixelY + 0.5f;
        float edge0 = ((x1 - sampleX) * (y2 - sampleY) - (x2 - sampleX) * (y1 - sampleY)) * orientation;
        float edge1 = ((x2 - sampleX) * (y0 - sampleY) - (x0 - sampleX) * (y2 - sampleY)) * orientation;
        float edge2 = ((x0 - sampleX) * (y1 - sampleY) - (x1 - sampleX) * (y0 - sampleY)) * orientation;
        const float depthStepX = (stepE0X * z0 + stepE1X * z1 + stepE2X * z2) * inverseAbsArea;

        for (int pixelY = minPixelY; pixelY <= maxPixelY; pixelY++) {
            float rowEdge0 = edge0;
            float rowEdge1 = edge1;
            float rowEdge2 = edge2;
            float depth = (rowEdge0 * z0 + rowEdge1 * z1 + rowEdge2 * z2) * inverseAbsArea;
            const size_t rowOffset = static_cast<size_t> (pixelY) * static_cast<size_t> (renderWidth);
            for (int pixelX = minPixelX; pixelX <= maxPixelX; pixelX++) {
                if (rowEdge0 >= 0.0f && rowEdge1 >= 0.0f && rowEdge2 >= 0.0f) {
                    const size_t pixelIndex = rowOffset + static_cast<size_t> (pixelX);
                    if (depth > depthBuffer[pixelIndex]) {
                        depthBuffer[pixelIndex] = depth;
                        image[pixelIndex * 3 + 0] = static_cast<unsigned char> (red);
                        image[pixelIndex * 3 + 1] = static_cast<unsigned char> (green);
                        image[pixelIndex * 3 + 2] = static_cast<unsigned char> (blue);
                    }
                }
                rowEdge0 += stepE0X;
                rowEdge1 += stepE1X;
                rowEdge2 += stepE2X;
                depth += depthStepX;
            }
            edge0 += stepE0Y;
            edge1 += stepE1Y;
            edge2 += stepE2Y;
        }
    }
    g_thumbRasterMs = std::chrono::duration<double, std::milli> (
        std::chrono::steady_clock::now () - rasterStart).count ();

    // Box-downsample (supersample x supersample) to the requested size.
    std::vector<unsigned char> output (static_cast<size_t> (outWidth) * static_cast<size_t> (outHeight) * 3);
    const int sampleCount = supersample * supersample;
    const int halfCount = sampleCount / 2;
    for (int outY = 0; outY < outHeight; outY++) {
        for (int outX = 0; outX < outWidth; outX++) {
            int sumRed = 0;
            int sumGreen = 0;
            int sumBlue = 0;
            for (int sampleY = 0; sampleY < supersample; sampleY++) {
                const size_t rowOffset = (static_cast<size_t> (outY * supersample + sampleY))
                                       * static_cast<size_t> (renderWidth);
                for (int sampleX = 0; sampleX < supersample; sampleX++) {
                    const size_t pixelIndex = (rowOffset + static_cast<size_t> (outX * supersample + sampleX)) * 3;
                    sumRed += image[pixelIndex + 0];
                    sumGreen += image[pixelIndex + 1];
                    sumBlue += image[pixelIndex + 2];
                }
            }
            const size_t outIndex = (static_cast<size_t> (outY) * static_cast<size_t> (outWidth)
                                     + static_cast<size_t> (outX)) * 3;
            output[outIndex + 0] = static_cast<unsigned char> ((sumRed + halfCount) / sampleCount);
            output[outIndex + 1] = static_cast<unsigned char> ((sumGreen + halfCount) / sampleCount);
            output[outIndex + 2] = static_cast<unsigned char> ((sumBlue + halfCount) / sampleCount);
        }
    }

    const std::chrono::steady_clock::time_point pngStart = std::chrono::steady_clock::now ();
    const bool pngOk = WritePngFile (thumbPath, outWidth, outHeight, output);
    g_thumbPngMs = std::chrono::duration<double, std::milli> (
        std::chrono::steady_clock::now () - pngStart).count ();
    return pngOk;
}

static double g_lastThumbnailMilliseconds = 0.0;

static int RenderThumbnailTimed (const Handle (TDocStd_Document)& document,
                                 const char* thumbPath, int thumbWidth, int thumbHeight)
{
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now ();
    const bool ok = RenderDocumentThumbnail (document, thumbPath, thumbWidth, thumbHeight);
    const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now () - start;
    g_lastThumbnailMilliseconds = elapsed.count ();
    return ok ? ConvertResult_Ok : ConvertResult_ThumbnailFailed;
}

} // namespace

// ---------------------------------------------------------------------------
// Public conversion entry points (GLB only)
// ---------------------------------------------------------------------------

// Returns 0 on success, non-zero error code; writes the GLB to outPath (MEMFS).
int ConvertStepToGlb (const uint8_t* bytes, int len, const char* outPath, double deflectionMm)
{
    if (bytes == nullptr || len <= 0 || outPath == nullptr) {
        return ConvertResult_InvalidInput;
    }
    if (!(deflectionMm > 0.0)) {
        return ConvertResult_InvalidInput;
    }
    try {
        Handle (TDocStd_Document) document;
        const int buildResult = BuildDocumentFromStep (bytes, len, deflectionMm, document);
        if (buildResult != ConvertResult_Ok) {
            return buildResult;
        }
        return WriteDocumentToGlb (document, outPath);
    } catch (...) {
        return ConvertResult_Exception;
    }
}

int ConvertIgesToGlb (const uint8_t* bytes, int len, const char* outPath, double deflectionMm)
{
    if (bytes == nullptr || len <= 0 || outPath == nullptr) {
        return ConvertResult_InvalidInput;
    }
    if (!(deflectionMm > 0.0)) {
        return ConvertResult_InvalidInput;
    }
    try {
        Handle (TDocStd_Document) document;
        const int buildResult = BuildDocumentFromIges (bytes, len, deflectionMm, document);
        if (buildResult != ConvertResult_Ok) {
            return buildResult;
        }
        return WriteDocumentToGlb (document, outPath);
    } catch (...) {
        std::remove ("/tmp/occt-convert-input.igs");
        return ConvertResult_Exception;
    }
}

//! Selects the GLB node name format (0=Empty, 1=Product, 2=Instance,
//! 3=InstanceOrProduct (default), 4=ProductOrInstance, 5=ProductAndInstance,
//! 6=ProductAndInstanceAndOcaf).  Returns the previous value, or -1 for an
//! invalid mode.
int SetNodeNameFormat (int theFormat)
{
    if (theFormat < 0 || theFormat > 6) {
        return -1;
    }
    const int aPrevious = g_nodeNameFormat;
    g_nodeNameFormat = theFormat;
    return aPrevious;
}

//! Returns the current GLB node name format (RWMesh_NameFormat value).
int GetNodeNameFormat ()
{
    return g_nodeNameFormat;
}

// ---------------------------------------------------------------------------
// Public conversion entry points (STL only; GLB + STL can be composed by the
// caller with two calls, importing the model once per call).
// ---------------------------------------------------------------------------

int ConvertStepToStl (const uint8_t* bytes, int len, const char* outPath, double deflectionMm, bool binary)
{
    if (bytes == nullptr || len <= 0 || outPath == nullptr) {
        return ConvertResult_InvalidInput;
    }
    if (!(deflectionMm > 0.0)) {
        return ConvertResult_InvalidInput;
    }
    try {
        Handle (TDocStd_Document) document;
        const int buildResult = BuildDocumentFromStep (bytes, len, deflectionMm, document);
        if (buildResult != ConvertResult_Ok) {
            return buildResult;
        }
        return WriteDocumentToStl (document, outPath, binary);
    } catch (const std::bad_alloc&) {
        return ConvertResult_TooLarge;
    } catch (...) {
        return ConvertResult_Exception;
    }
}

int ConvertIgesToStl (const uint8_t* bytes, int len, const char* outPath, double deflectionMm, bool binary)
{
    if (bytes == nullptr || len <= 0 || outPath == nullptr) {
        return ConvertResult_InvalidInput;
    }
    if (!(deflectionMm > 0.0)) {
        return ConvertResult_InvalidInput;
    }
    try {
        Handle (TDocStd_Document) document;
        const int buildResult = BuildDocumentFromIges (bytes, len, deflectionMm, document);
        if (buildResult != ConvertResult_Ok) {
            return buildResult;
        }
        return WriteDocumentToStl (document, outPath, binary);
    } catch (const std::bad_alloc&) {
        return ConvertResult_TooLarge;
    } catch (...) {
        std::remove ("/tmp/occt-convert-input.igs");
        return ConvertResult_Exception;
    }
}

// ---------------------------------------------------------------------------
// Public conversion entry points (GLB + PNG thumbnail)
// ---------------------------------------------------------------------------

int ConvertStepToGlbWithThumbnail (const uint8_t* bytes, int len, const char* glbPath,
                                   const char* thumbPath, int thumbWidth, int thumbHeight,
                                   double deflectionMm)
{
    if (bytes == nullptr || len <= 0 || glbPath == nullptr || thumbPath == nullptr) {
        return ConvertResult_InvalidInput;
    }
    if (!(deflectionMm > 0.0) || thumbWidth <= 0 || thumbHeight <= 0) {
        return ConvertResult_InvalidInput;
    }
    try {
        Handle (TDocStd_Document) document;
        const int buildResult = BuildDocumentFromStep (bytes, len, deflectionMm, document);
        if (buildResult != ConvertResult_Ok) {
            return buildResult;
        }
        const int glbResult = WriteDocumentToGlb (document, glbPath);
        if (glbResult != ConvertResult_Ok) {
            return glbResult;
        }
        return RenderThumbnailTimed (document, thumbPath, thumbWidth, thumbHeight);
    } catch (...) {
        return ConvertResult_Exception;
    }
}

int ConvertIgesToGlbWithThumbnail (const uint8_t* bytes, int len, const char* glbPath,
                                   const char* thumbPath, int thumbWidth, int thumbHeight,
                                   double deflectionMm)
{
    if (bytes == nullptr || len <= 0 || glbPath == nullptr || thumbPath == nullptr) {
        return ConvertResult_InvalidInput;
    }
    if (!(deflectionMm > 0.0) || thumbWidth <= 0 || thumbHeight <= 0) {
        return ConvertResult_InvalidInput;
    }
    try {
        Handle (TDocStd_Document) document;
        const int buildResult = BuildDocumentFromIges (bytes, len, deflectionMm, document);
        if (buildResult != ConvertResult_Ok) {
            return buildResult;
        }
        const int glbResult = WriteDocumentToGlb (document, glbPath);
        if (glbResult != ConvertResult_Ok) {
            return glbResult;
        }
        return RenderThumbnailTimed (document, thumbPath, thumbWidth, thumbHeight);
    } catch (...) {
        std::remove ("/tmp/occt-convert-input.igs");
        return ConvertResult_Exception;
    }
}

//! Duration of the last thumbnail pass in milliseconds (diagnostic only).
double GetLastThumbnailMs ()
{
    return g_lastThumbnailMilliseconds;
}

//! Per-phase breakdown of the last thumbnail pass (diagnostic only).
std::string GetLastThumbnailBreakdown ()
{
    char buffer[256];
    std::snprintf (buffer, sizeof (buffer), "labels=%.1f count=%.1f fill=%.1f raster=%.1f png=%.1f",
                   g_thumbLabelColorMs, g_thumbCountMs, g_thumbFillMs, g_thumbRasterMs, g_thumbPngMs);
    return std::string (buffer);
}

// ---------------------------------------------------------------------------
// Embind entry points
// ---------------------------------------------------------------------------

static int ConvertStepToGlbFromPtr (uintptr_t bytesPtr, int len, const std::string& outPath, double deflectionMm)
{
    return ConvertStepToGlb (reinterpret_cast<const uint8_t*> (bytesPtr), len, outPath.c_str (), deflectionMm);
}

static int ConvertIgesToGlbFromPtr (uintptr_t bytesPtr, int len, const std::string& outPath, double deflectionMm)
{
    return ConvertIgesToGlb (reinterpret_cast<const uint8_t*> (bytesPtr), len, outPath.c_str (), deflectionMm);
}

static int ConvertStepToGlbWithThumbnailFromPtr (uintptr_t bytesPtr, int len, const std::string& glbPath,
                                                 const std::string& thumbPath, int thumbWidth,
                                                 int thumbHeight, double deflectionMm)
{
    return ConvertStepToGlbWithThumbnail (reinterpret_cast<const uint8_t*> (bytesPtr), len,
                                          glbPath.c_str (), thumbPath.c_str (),
                                          thumbWidth, thumbHeight, deflectionMm);
}

static int ConvertIgesToGlbWithThumbnailFromPtr (uintptr_t bytesPtr, int len, const std::string& glbPath,
                                                 const std::string& thumbPath, int thumbWidth,
                                                 int thumbHeight, double deflectionMm)
{
    return ConvertIgesToGlbWithThumbnail (reinterpret_cast<const uint8_t*> (bytesPtr), len,
                                          glbPath.c_str (), thumbPath.c_str (),
                                          thumbWidth, thumbHeight, deflectionMm);
}

static int ConvertStepToStlFromPtr (uintptr_t bytesPtr, int len, const std::string& outPath,
                                       double deflectionMm, bool binary)
{
    return ConvertStepToStl (reinterpret_cast<const uint8_t*> (bytesPtr), len, outPath.c_str (),
                             deflectionMm, binary);
}

static int ConvertIgesToStlFromPtr (uintptr_t bytesPtr, int len, const std::string& outPath,
                                       double deflectionMm, bool binary)
{
    return ConvertIgesToStl (reinterpret_cast<const uint8_t*> (bytesPtr), len, outPath.c_str (),
                             deflectionMm, binary);
}

EMSCRIPTEN_BINDINGS (occtconvert)
{
    emscripten::function ("ConvertStepToGlb", &ConvertStepToGlbFromPtr);
    emscripten::function ("ConvertIgesToGlb", &ConvertIgesToGlbFromPtr);
    emscripten::function ("ConvertStepToGlbWithThumbnail", &ConvertStepToGlbWithThumbnailFromPtr);
    emscripten::function ("ConvertIgesToGlbWithThumbnail", &ConvertIgesToGlbWithThumbnailFromPtr);
    emscripten::function ("ConvertStepToStl", &ConvertStepToStlFromPtr);
    emscripten::function ("ConvertIgesToStl", &ConvertIgesToStlFromPtr);

    emscripten::function ("SetNodeNameFormat", &SetNodeNameFormat);
    emscripten::function ("GetNodeNameFormat", &GetNodeNameFormat);
    emscripten::function ("GetLastThumbnailMs", &GetLastThumbnailMs);
    emscripten::function ("GetLastThumbnailBreakdown", &GetLastThumbnailBreakdown);
}

#endif
