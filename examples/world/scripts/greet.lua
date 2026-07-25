-- SCRP verb body (MOO-style): wrapped as function(actor, arg) by the
-- loader and registered as mud.verb["<vnum>:greet"].
mud.say("The air shimmers. Welcome, " .. actor .. ".")
if arg and #arg > 0 then
    mud.log("greet verb arg: " .. arg)
end
