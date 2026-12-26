.pragma library

// RAV-309: what the hover card and the menu of a split call the same two actions, by its shape
// (TabManager.splitInfo().shape). PaletteProvider's splitActionTitle says the same.

function swap(shape) {
    return shape === "stack" ? qsTr("Swap places") : qsTr("Swap sides")
}

function even(shape) {
    return shape === "row" ? qsTr("Even widths") : (shape === "stack" ? qsTr("Even heights") : qsTr("Even sizes"))
}
