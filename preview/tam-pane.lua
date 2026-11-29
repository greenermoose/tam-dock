-- Start tam-pane with the dock's build directory first on PATH.
tp.on("startup", function()
  tp.spawn{"tam-dock", "--menu-control"}
end)

tp.bind("Meta+Space", function()
  tp.spawn{"tam-dock", "menu", "toggle"}
end, { desc = "Dock Go menu" })
tp.bind("Ctrl+F12", function()
  tp.spawn{"tam-dock", "menu", "toggle", "apps"}
end, { desc = "Dock Apps menu" })
tp.mouse_bind("Meta+mouse:273", tp.dsp.mouse_move("tam-dock menu toggle start"),
  { desc = "Move window / Dock Start menu" })
