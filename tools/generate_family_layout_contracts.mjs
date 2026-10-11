import fs from "node:fs";
import path from "node:path";

const outputRoot = "D:/Projects/OurPlugins/contracts";
const specs = [
  // Resizable editors are declared at the host-resolved default canvas used by
  // native screenshot proof. Their JUCE layout remains proportional internally.
  { name: "Zoro Crush", width: 672, height: 480, body: ["tone_graph", "character_controls"] },
  { name: "Zoro EQ3", width: 980, height: 600, body: ["input_meter", "eq_graph", "band_controls", "output_meter"] },
  { name: "Zoro Limiter", width: 907, height: 573, body: ["threshold_input", "dynamics_graph", "gain_reduction", "output_controls"] },
  { name: "Zoro Mic", width: 1000, height: 700, body: ["input_metering", "mic_response", "profile_controls", "output_metering"] },
  { name: "Zoro Shape", width: 907, height: 570, body: ["band_controls", "live_shape_graph", "master_controls"] },
  { name: "Zoro Tracking", width: 960, height: 440, body: ["capture_stage", "clean_stage", "control_stage", "finish_stage"] },
  { name: "Zoro Comp", width: 906, height: 548, body: ["detector_controls", "compression_graph", "timing_output_controls"] }
];

const even = value => Math.floor(value / 2) * 2;

function addBranch(boxes, id, level, parent, x, y, width, height, orientation = "") {
  boxes.push({ id, level, parent, orientation, x, y, width, height });
}

function buildContract(spec) {
  const boxes = [];
  const margin = 12;
  const headerH = 48;
  const footerH = 40;
  const gap = 8;
  const fullW = even(spec.width - margin * 2);
  const bodyY = margin + headerH + gap;
  const bodyH = even(spec.height - bodyY - footerH - gap - margin);
  const footerY = bodyY + bodyH + gap;

  addBranch(boxes, "header", "full_container", "canvas", margin, margin, fullW, headerH, "horizontal");
  addBranch(boxes, "main_body", "full_container", "canvas", margin, bodyY, fullW, bodyH, "horizontal");
  addBranch(boxes, "footer", "full_container", "canvas", margin, footerY, fullW, footerH, "horizontal");

  const makeLeaf = (base, parent, x, y, width, height) => {
    addBranch(boxes, `${base}_sub`, "sub_container", parent, x + 4, y + 4, width - 8, height - 8);
    addBranch(boxes, `${base}_module`, "module_container", `${base}_sub`, x + 8, y + 8, width - 16, height - 16);
    addBranch(boxes, `${base}_component`, "component", `${base}_module`, x + 12, y + 12, width - 24, height - 24);
  };

  addBranch(boxes, "header_identity", "container", "header", margin + 4, margin + 4, fullW - 8, headerH - 8);
  makeLeaf("header_identity", "header_identity", margin + 4, margin + 4, fullW - 8, headerH - 8);

  const innerX = margin + 4;
  const innerY = bodyY + 4;
  const innerW = fullW - 8;
  const innerH = bodyH - 8;
  const columnGap = 8;
  const columnW = even((innerW - columnGap * (spec.body.length - 1)) / spec.body.length);
  let x = innerX;
  spec.body.forEach((name, index) => {
    const width = index === spec.body.length - 1 ? innerX + innerW - x : columnW;
    addBranch(boxes, name, "container", "main_body", x, innerY, width, innerH);
    makeLeaf(name, name, x, innerY, width, innerH);
    x += width + columnGap;
  });

  addBranch(boxes, "footer_status", "container", "footer", margin + 4, footerY + 4, fullW - 8, footerH - 8);
  makeLeaf("footer_status", "footer_status", margin + 4, footerY + 4, fullW - 8, footerH - 8);

  return {
    version: 1,
    generator_version: 2,
    provenance: "declared",
    source_path: `OurPlugins/contracts/${spec.name}.layout.json`,
    canvas: { width: spec.width, height: spec.height },
    boxes
  };
}

fs.mkdirSync(outputRoot, { recursive: true });
for (const spec of specs) {
  const destination = path.join(outputRoot, `${spec.name}.layout.json`);
  fs.writeFileSync(destination, `${JSON.stringify(buildContract(spec), null, 2)}\n`);
  process.stdout.write(`${destination}\n`);
}
