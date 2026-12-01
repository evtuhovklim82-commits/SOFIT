# GRAFIS 26 file exchange

This is a SOFIT 6 development preview. Exchange results must be verified in the receiving CAD system before using the exported files in production.

## Format findings

| Format | Vendor documentation | Preview scope |
| --- | --- | --- |
| AutoCAD DXF | GRAFIS can export perimeters for different sizes on different layers. This mode does not produce grading rules. | Existing ASCII DXF preview and geometry exchange. Source layers are retained. Windows and binary DXF variants are outside the current text reader. |
| AAMA DXF | GRAFIS offers multiple dialects. Its `noRUL` configuration exports size perimeters in the DXF. Other configurations generally pair a sample-size DXF with a same-name RUL. | Shared apparel-block reader and single-size exporter. The reader does not claim that every file with apparel blocks is AAMA. |
| ASTM DXF | The `GradedNest` profile exports size perimeters without a separate RUL. ASTM D6673 defines layers and annotations beyond those in AAMA. | Reads a subset of named pieces in separate blocks and recognizes the ASTM version marker. Select one size to import. Exports a single-size geometry subset. |
| RUL | An accompanying text table of DELTA rules describes X/Y offsets by size. DXF grade-point identifiers and reference geometry are needed to apply the table. | Opens, previews and writes metric copies of supported DELTA tables. Read values use millimetres and Y up. Copying normalizes supported metadata and precision to 0.01 mm. It does not bind rules to pieces or transfer grading into a SOFIT project. |
| MDL | GRAFIS documents use of production model and module files under the MDL extension. The documentation reviewed does not supply a byte-level or record specification. | No direct parser or writer and no inference from the file extension. GRAFIS-specific numeric file extensions are also outside this implementation. |

Sources: [GRAFIS export formats](https://help.grafis.de/en-gb/Content/ExportIImport/Exportformate_und_deren_Besonderheiten.htm), [grade-rule import](https://help.grafis.de/en-gb/Content/ExportIImport/Import_von_Sprungwertschnitten.htm), [export procedure](https://help.grafis.de/en-gb/Content/ExportIImport/Schrittfolge_fuer_den_Export.htm), [production model](https://help.grafis.de/en-gb/Content/Schnittbildlegen/Produktionsmodell_erstellen.htm), [ASTM D6673-04](https://store.astm.org/d6673-04.html).

## Geometry and metadata

Layer 1 becomes the editable cutting contour. The import needs a closed, simple boundary. The sewing contour on layer 14, when present, stays separate as construction geometry. SOFIT does not derive original allowance widths or allowance junction rules from those outlines. Slit notch points with an explicit positive depth and direction can be imported as construction geometry. Other notch subtypes and width/depth conventions require dedicated mapping. A straight grainline transfers its orientation. Supported internal strokes and geometry, grade reference lines without point bindings, internal cutouts and drill positions are imported as construction objects. Imported source layers are retained for re-export, but SOFIT's construction objects have no GRAFIS tool semantics. Export represents supported marks as geometry. Sample-size quantities may supply the total count for another size of the same named piece. Separate left/right quantities are not retained.

An apparel export is one evaluated size. Quadratic boundaries are vectorized using SOFIT's contour geometry, and other supported curve strokes are flattened. The file uses millimetres at 1:1. Supported labels include piece name, size and quantity. Preview checkboxes provide layer selection. There is no interactive rule-point mapping, size-standard conversion, configurable symbol dictionary, or reconstruction of SOFIT/GRAFIS formulas and history. Keep the native project to retain those data.

## Interoperability verification

SOFIT's automated tests use its own garment construction scenarios and compare cutting outline dimensions, names, size labels, quantity, marks and the separate sewing contour. The legacy project tests continue to exercise the existing native format. An internal round trip does not demonstrate that GRAFIS reads the files.

For a GRAFIS 26 workstation, use the same five shapes with at least two sizes. For each shape, export AAMA `noRUL`, ASTM `GradedNest`, and the default profiles with their companion RUL. Retain the GRAFIS release number, exact export configuration, original pairs, and expected part names, quantities and measurements. Include examples with both units, known 100 mm references, grade associations, curved boundaries, changing seam allowances, and named notch types. Import in SOFIT and compare against those measurements. Export one size from SOFIT, import it in GRAFIS using the chosen profile, and compare the cut and sew contours, grain direction and marks. Log any rejected layers or details with file and piece identifiers. Record different semantics even if the outlines look alike.

For MDL research, supply a vendor specification or permission to analyze lawfully obtained paired files saved by a known GRAFIS release. The smallest useful pairs are an empty or single rectangular model, an otherwise identical file with one changed numerical field, and a multi-size model with a linked module. Production-model files and module files need separate evidence. Retain accompanying native files needed to open the model.

## External samples used in development

The publicly available [ksons/astm-parser fixtures](https://github.com/ksons/astm-parser/tree/main/packages/astm-parser/test/data/dxf) include a paired example `GLX4802S19_AAMA.DXF` and `GLX4802S19_ASTM.DXF`. The two files yielded the same 14 size labels and cutting bounds for the three base-size pieces in SOFIT. The fixture `clo-box.dxf` also imported with explicit inch conversion. These files are external interoperability inputs and are not distributed with SOFIT. Variant notch records in the paired sample lack an explicit supported direction and width/depth combination and are reported by the reader. These fixtures do not establish that the exporting application was GRAFIS 26 or that GRAFIS can open SOFIT's output.
