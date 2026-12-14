.pragma library

var PALETTES = {
    light: {
        bg: "#FFFFFF",
        ink: "#1F2328",
        muted: "#5B636E",
        quote: "#3A414A",
        rule: "#E3E6EA",
        codeBg: "#F3F4F6",
        codeInk: "#B4236A"
    },
    dark: {
        bg: "#111318",
        ink: "#E4E4E1",
        muted: "#9AA1AC",
        quote: "#C9CCD1",
        rule: "#2A2E36",
        codeBg: "#1B1E25",
        codeInk: "#F2A8C8"
    },
    sepia: {
        bg: "#F4ECD8",
        ink: "#433422",
        muted: "#7A6650",
        quote: "#5A4630",
        rule: "#DCCDAE",
        codeBg: "#EADFC4",
        codeInk: "#8A3B12"
    }
};

function resolve(themeName, appDark) {
    var key = String(themeName || "match");
    if (key === "match")
        key = appDark ? "dark" : "light";
    var base = PALETTES[key] || PALETTES.light;
    return {
        key: key,
        bg: base.bg,
        ink: base.ink,
        muted: base.muted,
        quote: base.quote,
        rule: base.rule,
        codeBg: base.codeBg,
        codeInk: base.codeInk
    };
}
