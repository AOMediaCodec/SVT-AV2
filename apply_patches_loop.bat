for %%f in (*.patch) do (
git apply %%f
)
pause