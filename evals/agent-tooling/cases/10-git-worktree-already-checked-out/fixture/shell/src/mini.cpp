// Called after removing the closed tab from the Mini Ravel window.
bool shouldCloseWindow(int remainingTabs)
{
    return remainingTabs == 0;
}
