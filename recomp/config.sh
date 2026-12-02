# Settings shared by launch.sh, editor.sh and test_launch.sh.
# Edit TIG_STEAM_LIB if your arm64 libsteam_api.dylib lives somewhere else.
export TIG_STEAM_LIB="${TIG_STEAM_LIB:-$HOME/Documents/sdk/redistributable_bin/osx/libsteam_api.dylib}"
export SteamAppId="${SteamAppId:-251630}" SteamGameId="${SteamGameId:-251630}"
export TIG_TRACE_EXC=1
