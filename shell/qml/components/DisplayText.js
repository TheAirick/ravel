.pragma library

function clean(value) {
    return String(value || "").replace(/[\u0000-\u001f\u007f-\u009f\u061c\u200e\u200f\u2028-\u202e\u2066-\u2069]/g, "")
}

// Substitutions are data, even if a page title or app name includes another %1.
function format(pattern) {
    const values = arguments
    return pattern.replace(/%([1-9])/g, function(match, index) {
        return clean(values[Number(index)])
    })
}
