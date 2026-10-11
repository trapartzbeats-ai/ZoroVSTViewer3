import fs from "node:fs";
import path from "node:path";

const root = "D:/Projects/OurPlugins/Plugins";
const plugins = [
  "ZoroComp", "ZoroCrush", "ZoroDeEss", "ZoroEQ", "ZoroEQ3", "ZoroGate",
  "ZoroLimiter", "ZoroMic", "ZoroPreAmp", "ZoroRoom", "ZoroShape", "ZoroTone", "ZoroTracking"
];

for (const plugin of plugins) {
  const file = path.join(root, plugin, "PluginProcessor.cpp");
  let source = fs.readFileSync(file, "utf8");
  if (!source.includes('Shared/Parameters/ZoroParameterMetadata.h')) {
    const firstIncludeEnd = source.indexOf("\n") + 1;
    source = source.slice(0, firstIncludeEnd)
      + '#include "Shared/Parameters/ZoroParameterMetadata.h"\n'
      + source.slice(firstIncludeEnd);
  }
  source = source.replaceAll("std::make_unique<juce::AudioParameterFloat>", "zoro::parameters::makeFloat");
  fs.writeFileSync(file, source);
  process.stdout.write(`${file}\n`);
}
