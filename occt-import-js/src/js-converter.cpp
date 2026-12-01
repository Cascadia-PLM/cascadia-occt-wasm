#ifdef EMSCRIPTEN

#include <emscripten/bind.h>

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include <BRepMesh_IncrementalMesh.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <IGESCAFControl_Reader.hxx>
#include <Message_ProgressRange.hxx>
#include <NCollection_IndexedDataMap.hxx>
#include <NCollection_Sequence.hxx>
#include <RWGltf_CafWriter.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPControl_Reader.hxx>
#include <TCollection_AsciiString.hxx>
#include <TDF_Label.hxx>
#include <TDocStd_Document.hxx>
#include <TopoDS_Shape.hxx>
#include <UnitsMethods_LengthUnit.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>

// Result codes returned to JavaScript (0 == success).
enum ConvertResult
{
    ConvertResult_Ok            = 0,
    ConvertResult_ReadFailed    = 1,
    ConvertResult_TransferFailed = 2,
    ConvertResult_EmptyShape    = 3,
    ConvertResult_WriteFailed   = 4,
    ConvertResult_Exception     = 5,
    ConvertResult_InvalidInput  = 6
};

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

static int WriteDocumentToGlb (const Handle (TDocStd_Document)& document, const char* outPath)
{
    RWGltf_CafWriter writer (TCollection_AsciiString (outPath), true);
    NCollection_IndexedDataMap<TCollection_AsciiString, TCollection_AsciiString> fileInfo;
    fileInfo.Add (TCollection_AsciiString ("generator"),
                  TCollection_AsciiString ("occt-convert-js (OCCT 8.0.2)"));
    if (!writer.Perform (document, fileInfo, Message_ProgressRange ())) {
        return ConvertResult_WriteFailed;
    }
    return ConvertResult_Ok;
}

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
        Handle (TDocStd_Document) document = CreateXcafDocument ();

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

        int meshResult = MeshDocument (document, deflectionMm);
        if (meshResult != ConvertResult_Ok) {
            return meshResult;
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

    // IGESCAFControl_Reader has no ReadStream, so the bytes are written to a
    // temporary MEMFS file and read back through the regular reader.
    const char* dummyFileName = "/tmp/occt-convert-input.igs";
    try {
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

        Handle (TDocStd_Document) document = CreateXcafDocument ();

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

        int meshResult = MeshDocument (document, deflectionMm);
        if (meshResult != ConvertResult_Ok) {
            return meshResult;
        }
        return WriteDocumentToGlb (document, outPath);
    } catch (...) {
        std::remove (dummyFileName);
        return ConvertResult_Exception;
    }
}

// Embind entry points: JavaScript passes the address of a buffer allocated with
// Module._malloc (see Module.HEAPU8.set) and reads the resulting GLB back with
// Module.FS.readFile(outPath).
static int ConvertStepToGlbFromPtr (uintptr_t bytesPtr, int len, const std::string& outPath, double deflectionMm)
{
    return ConvertStepToGlb (reinterpret_cast<const uint8_t*> (bytesPtr), len, outPath.c_str (), deflectionMm);
}

static int ConvertIgesToGlbFromPtr (uintptr_t bytesPtr, int len, const std::string& outPath, double deflectionMm)
{
    return ConvertIgesToGlb (reinterpret_cast<const uint8_t*> (bytesPtr), len, outPath.c_str (), deflectionMm);
}

EMSCRIPTEN_BINDINGS (occtconvert)
{
    emscripten::function ("ConvertStepToGlb", &ConvertStepToGlbFromPtr);
    emscripten::function ("ConvertIgesToGlb", &ConvertIgesToGlbFromPtr);
}

#endif
