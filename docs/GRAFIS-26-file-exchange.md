# GRAFIS 26 file exchange

SOFIT 6 development preview. Exchange results must be verified in the receiving CAD system before using the exported files in production.

| Format | Vendor documentation | Preview scope |
| --- | --- | --- |
| AutoCAD DXF | GRAFIS can export perimeters for different sizes on different layers. This mode does not produce grading rules. | Existing ASCII DXF preview and geometry exchange. Source layers are retained. Binary DXF, general splines and nonplanar entities remain outside the text reader. |
| AAMA DXF | GRAFIS offers multiple dialects. Its `noRUL` configuration exports size perimeters in the DXF. Other configurations generally pair a sample-size DXF with a same-name RUL. | Shared apparel-block reader and single-size exporter. The reader does not claim that every file with apparel blocks is AAMA. |
| ASTM DXF | The `GradedNest` profile exports size perimeters without a separate RUL. ASTM D6673 defines additional layers and annotations. | Reads supported named pieces in separate blocks and recognizes the ASTM version marker. Select one size to import without rules. Exports a single-size geometry subset and an ASTM-style DXF/RUL pair. |
| RUL | A companion text DELTA table describes X/Y offsets by size. To apply it, the DXF provides point identifiers and reference geometry. | Opens, previews and writes metric copies of supported DELTA tables. A paired import resolves rules and builds the editable SOFIT size range. |
| MDL | GRAFIS documents construction and production models and library modules, with MDL used in model and module workflows. | Direct MDL reading and writing are deferred. The documentation reviewed lacks a record or binary specification. GRAFIS-specific numeric file extensions are also outside this implementation. |

Sources: [GRAFIS export formats](https://help.grafis.de/en-gb/Content/ExportIImport/Exportformate_und_deren_Besonderheiten.htm), [grade-rule import](https://help.grafis.de/en-gb/Content/ExportIImport/Import_von_Sprungwertschnitten.htm), [export procedure](https://help.grafis.de/en-gb/Content/ExportIImport/Schrittfolge_fuer_den_Export.htm), [data layout](https://help.grafis.de/de-de/Content/Grundlegendes/Die_Grafis-Datenstruktur.htm), [production model](https://help.grafis.de/en-gb/Content/Schnittbildlegen/Produktionsmodell_erstellen.htm), [library module](https://help.grafis.de/en-gb/Content/Module/Modul_in_der_Holenliste_ablegen.htm), [ASTM D6673-04](https://store.astm.org/d6673-04.html).

## DXF with an accompanying RUL

1. Choose **File → Import DXF + RUL**. Open the sample-size DXF. SOFIT uses a same-name RUL in the same folder if present, or prompts for the companion file.
2. Review the sample preview and the diagnostic counts. A DXF grade association uses `# <rule id>` and an optional alternate grade-axis identifier. The text must share the coordinates and layer of the point it grades. An unlabelled layer 5 line defines the default axis. The global DXF X axis is used when no default line is present. Named axes must be unambiguous. Units are normalized to millimetres and Y is flipped to match SOFIT's canvas. Missing references, inconsistent grade tables, ambiguous shared points and invalid projected contours reject the pair.
3. Accept the import to create the full RUL size range. Open **Grading → Sizes, Measurements and Grade Rules** to edit the imported offsets, save the project or undo the import. Points without a rule stay fixed and are counted in the confirmation. Delta interpolation for untagged curve vertices, splitting conflicting rules at a shared native point and importing native formulas are outside this preview.
4. Choose **File → Export DXF + RUL** and give the pair a new name. The pair is staged together, checked by reopening every size, and published only after those checks pass. Both outputs use the source's evaluated geometry. A re-export of an imported size range retains its named sample size and the order of the RUL sizes. Compatible vectorized curves with different vertex counts are sampled on a common path grid, anchored where identifiable. Non-matching path layouts, conflicting offsets, excessive vertex/rule counts and RUL size labels outside the supported ASCII grammar are rejected. Exported notch anchors move in each size. Notch shape, length and angle come from the sample size. Reference geometry is exported using global grading axes. Individual AAMA/ASTM DXF remains available for projected sizes independently.

## Geometry and metadata

Layer 1 identifies an editable cut outline, which needs a closed, simple boundary. Closed seam lines on layer 14 can become the editable seam when the single-size import can reproduce a uniform cutting allowance from them to within 0.02 mm, checked in both directions. The original cut and sew geometry stays separate when that check fails or when using the paired import. The paired import retains independent rule associations for those contours.

Slit, V, T and castle notch geometry is supported when the anchor, direction, width and depth describe a usable shape. A missing angle can be inferred when the anchor is on a boundary segment with a unique normal. Inferred directions and shapes imported as graphic strokes are counted. The DXF/RUL association of a supported notch applies to its anchor. Dependent notch links and narrower dialect-specific notch conventions require the original data for review, and unsupported records are reported. Editable shaped strokes can be exported as internal lines, while a slit retains its notch layer in supported round trips.

Supported internal strokes, mirror, stripe and plaid reference lines, drill positions, and straight grainlines retain their geometry. The sample grainline supplies the native grain angle. Separate left/right counts are combined and reported. Vendor annotation text, certain drawing types and their application-specific semantics require manual review. AAMA/ASTM exchange moves evaluated geometry; keep the SOFIT project to retain formulas, constraints, seam links and modeling history.

## Verification to perform in GRAFIS 26

The internal and external-fixture checks can establish readable DXF and RUL files, matching sample and graded dimensions, and SOFIT’s editable rules. They cannot establish GRAFIS 26 workflow compatibility. Use the supplied five reference styles, with the base and two other sizes, in a licensed GRAFIS 26 installation.

- Record the GRAFIS build number from Info Centre and exact import/export settings, including units and the treatment of notch angles.
- Export default AAMA and ASTM with their companion RUL files, plus `noRUL` and `GradedNest` as controls. Preserve original names and files. Include 100 mm references, rotated grading axes, known allowance widths, curves and typed notches.
- Carry out both directions of exchange. Compare the cut and sew contours, grain direction, piece names and quantities, notch type and orientation, and the full size range. Report dimensional deviations and rejected layers. Compare pairs and single DXF separately.

The outside DXF inputs `GLX4802S19_AAMA.DXF`, `GLX4802S19_ASTM.DXF`, and `clo-box.dxf` are publicly available [parser fixtures](https://github.com/ksons/astm-parser/tree/main/packages/astm-parser/test/data/dxf). They are not distributed with SOFIT. They demonstrate additional dialect variation and do not identify themselves as verified GRAFIS 26 exports.

## MDL sample acquisition

Start with official documentation or ask the vendor for an interchange schema or authorized sample data. The [vendor download page](https://grafis.com/downloads-en) distinguishes training material from current releases and customer provision. Check that the release and license cover saving the examples. Use self-authored models on a licensed workstation or request written permission from the author or vendor.

1. In a separate collection create a new model. Save it twice without edits, then save an otherwise identical file with one change to the model name. This separates metadata from changes to geometry and from data that vary on successive saves.
2. Create one 200 × 100 mm rectangular part. Save a series of copies with one edit each: change one dimension, then add a 10 mm allowance, then add one notch, then add a hole and a grainline. Include one Cyrillic piece name in a separate variant.
3. Make a model with a curved piece, base size and two known graded sizes. Save a second version with one known grading displacement. Export the same styles as same-name AAMA and ASTM DXF/RUL pairs. Record the displacement, units and selected export profile.
4. Save a library module through the documented parts list into the `ST` folder. Save a separate model using the module, and a production model derived from the same construction. Preserve relevant neighboring project and module dependencies needed to open the models. Leave out license files, credentials and unrelated customer data.
5. For each file set, keep the exact GRAFIS build, the operations used to create it, a measurement table or screenshot, and the provenance and permission to use the files. Preserve the originals and perform analysis on copies. A direct writer also needs a reopen check in GRAFIS for each supported model and version.
