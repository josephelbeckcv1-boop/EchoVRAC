# EchoVRAC

to build run this 

cl main.cpp discord_auth.cpp discord_bot.cpp webhook_sender.cpp process_utils.cpp memory_reader.cpp admin_panel.cpp /EHsc /std:c++17 /link user32.lib kernel32.lib winhttp.lib ws2_32.lib shell32.lib ntdll.lib /SUBSYSTEM:CONSOLE /OUT:watchdog.exe
