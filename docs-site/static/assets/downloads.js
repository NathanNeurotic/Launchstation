(function () {
  "use strict";

  const selector = document.getElementById("download-selector");
  const options = Array.from(selector.querySelectorAll('input[type="checkbox"]'));
  const standard = document.getElementById("standard-downloads").href;
  const modular = document.getElementById("modular-downloads").href;
  const name = document.getElementById("download-name");
  const updates = document.getElementById("download-updates");
  const storageNote = document.getElementById("download-storage-note");
  const zip = document.getElementById("download-zip");
  const psu = document.getElementById("download-psu");
  const elf = document.getElementById("download-elf");

  function showDownload() {
    // The checkboxes follow the feature order in scripts/configure_variant.py.
    const features = options.filter(option => option.checked).map(option => option.value);
    const code = features.join("") || "CORE";
    const full = code === "NTMMMXPXIL" || code === "NTDSMMMXPXIL";
    const suffix = full ? (features.includes("DS") ? "-DS" : "") : "-" + code;
    const release = full ? standard : modular;
    const base = release.replace("/tag/", "/download/") + "/";
    const executable = "LAUNCHSTATION" + suffix + ".ELF";
    const folder = "APP_LAUNCHSTATION" + suffix;

    name.textContent = executable + (full ? " · Latest release" : " · Modular prerelease");
    updates.textContent = features.includes("NT")
      ? "In-app updates keep this feature selection."
      : "To update, download this build again.";
    storageNote.hidden = !(features.includes("MM") && features.includes("MX"));
    // Standard and DS ZIPs are published with build numbers in their names.
    zip.href = full ? standard : base + folder + ".zip";
    zip.textContent = full ? "Find ZIP on GitHub" : "Download ZIP";
    psu.href = base + folder + ".psu";
    elf.href = base + executable;
  }

  selector.addEventListener("change", showDownload);
  window.addEventListener("pageshow", showDownload);
  showDownload();
  selector.hidden = false;
})();
