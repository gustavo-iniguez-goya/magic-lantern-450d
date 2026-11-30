-- Console repaint test for the 450D (TODO item 12).
--
-- Copy this file to ML/SCRIPTS/ on the card and load the Lua module.
-- Enable it first: Scripts -> console_paint_test -> ON (this creates
-- ML/SCRIPTS/console_paint_test.en), then reboot.
-- Run it from:
--   Scripts -> Console paint test -> Run 30 s
--
-- The loop keeps printing for 30 s.  In photo mode, with the ML menu closed,
-- the full console is rendered into the idle buffer and repainted from its
-- cache every 20 ms.  Canon's normal-screen blits must not erase the text.
-- Remove the script after testing: the Lua module loads it at every boot.

local console_test = menu.new
{
    parent = "Scripts",
    name = "Console paint test",
    help = "Print a ticking line for 30 s to test Canon overpainting.",
    submenu =
    {
        {
            name = "Run 30 s",
            help = "Shows the full console and prints a counter every 100 ms.",
            run_in_separate_task = true,
            select = function()
                console.clear()
                console.show()

                -- The cached full-console path only runs when no ML menu is
                -- on screen.  Close it here; if this call is refused on your
                -- build, close the ML menu with the menu button instead.
                menu.close()

                for i = 1, 300 do
                    console.write(string.format(
                        "[%04d] console repaint test - Canon must not erase this line\n", i))
                    msleep(100)
                end

                console.write("done - hiding in 2 s\n")
                msleep(2000)
                console.hide()
            end,
        },
    },
}
