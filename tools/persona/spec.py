"""spec.py: the model of the "What you are" classifier (src/persona.c).

This file is the one source of the titles, the file groups, the word lists and the scalar features.
gen_tables.py writes src/persona_table.h from it. dataset.py makes the training profiles from it.
The C scanner measures the same raw values on a real disk.

A raw profile has:
  group count and bytes   one pair for each file group (GROUPS)
  name word counts        words in file names and folder names (the union of LEX)
  commit word counts      words in the subjects of the commits of the user (the union of CLEX)
  app flags               installed programs, from the Start menu and Program Files (the union of APPS)
  days                    for each file group, on how many days of the last year files changed or were opened
  scalars                 SCALARS

A title (T) tells the generator what a person with that title has on the disk.
  groups   mean file count of a group, for a person who has only this title
  lex      mean count of hits of a name lexicon
  apps     chance that the person has each program of an app lexicon
  git      repositories and the style of the commits
  scal     scalar values that are different from the background
"""

# --------------------------------------------------------------------------------------------------------
# File groups: id, label (plural, for the evidence lines), mean size in MB, extensions.
# --------------------------------------------------------------------------------------------------------
GROUPS = [
    ("c_cpp", "C and C++ files", 0.02, "c h cpp hpp cc cxx hh hxx inl"),
    ("csharp", "C# files", 0.01, "cs csproj sln xaml razor"),
    ("java", "Java and Kotlin files", 0.01, "java kt kts gradle"),
    ("python", "Python files", 0.01, "py pyw pyi"),
    ("js_ts", "JavaScript and TypeScript files", 0.01, "js jsx ts tsx mjs cjs"),
    ("web", "web page files", 0.02, "html htm css scss sass less vue svelte astro"),
    ("rust", "Rust files", 0.01, "rs"),
    ("go", "Go files", 0.01, "go"),
    ("shell", "shell scripts", 0.005, "sh bash zsh fish ps1 psm1 bat cmd"),
    ("sql", "SQL files", 0.05, "sql"),
    ("lua", "Lua files", 0.01, "lua"),
    ("php_ruby", "PHP and Ruby files", 0.01, "php rb erb"),
    ("mobile", "mobile app files", 0.5, "swift dart xib storyboard pbxproj apk aab ipa"),
    ("lowlevel", "assembly and hardware description files", 0.02, "asm s ld v sv vhdl"),
    ("shader", "shader files", 0.005, "glsl hlsl vert frag wgsl shader"),
    ("config", "configuration files", 0.01, "json yaml yml toml ini xml conf cfg env properties"),
    ("notebook", "notebooks", 0.5, "ipynb"),
    ("model", "model weight files", 900.0, "pt pth safetensors onnx gguf ckpt h5 pb tflite pkl joblib"),
    ("dataset", "data files", 20.0, "csv tsv parquet jsonl npy npz feather arrow hdf5"),
    ("stats", "statistics files", 1.0, "r rmd dta mat sas7bdat"),
    ("infra", "infrastructure files", 0.005, "tf tfvars hcl dockerfile nomad"),
    ("ai_agent", "instruction files for coding tools", 0.01, ""),
    ("dep_dir", "dependency folders", 0.0, ""),
    ("lock", "lock files", 0.3, ""),
    ("oss_meta", "open source project files", 0.01, ""),
    ("build_meta", "build files", 0.005, ""),
    ("dotfile", "dotfiles", 0.005, "ahk rasi"),
    ("binary", "build output files", 1.0, "dll lib obj o pdb class pyc so a exp ilk"),
    ("gameengine", "game engine files", 0.5, "unity prefab uasset umap tscn gd godot yyp gml rpgproject unitypackage tres"),
    ("mod", "game mod files", 30.0, "pak esp esm bsa ba2 vpk wad pk3 package ts4script osk litemod"),
    ("rom", "ROM files", 300.0, "nes sfc smc gba gb gbc nds 3ds n64 z64 cso chd gcm wbfs rvz xci nsp smd pce"),
    ("gamesave", "game saves and replays", 2.0, "sav dem rofl osr replay sc2replay w3g wotreplay srm state"),
    ("minecraft", "Minecraft files", 3.0, "mcworld schematic litematic mcfunction mca mcpack mcaddon nbt schem"),
    ("diskimage", "disk images", 3000.0, "iso img vhd vhdx vmdk qcow2 ova ovf vdi"),
    ("exe", "programs and installers", 60.0, "exe msi msix appx"),
    ("archive", "archives", 80.0, "zip rar 7z tar gz tgz bz2 xz zst"),
    ("torrent", "torrent files", 0.05, "torrent"),
    ("photo", "photos", 3.5, "jpg jpeg heic heif"),
    ("rawphoto", "RAW photos", 28.0, "cr2 cr3 nef arw dng raf orf rw2 xmp lrcat"),
    ("png", "PNG pictures", 1.2, "png"),
    ("memeimg", "GIF and WebP pictures", 1.5, "gif webp jfif"),
    ("artproj", "painting projects", 60.0, "psd psb kra clip sai sai2 xcf procreate ora mdp csp"),
    ("vector", "design files", 6.0, "ai svg eps cdr afdesign afphoto fig sketch xd indd afpub"),
    ("model3d", "3D models", 25.0, "blend fbx gltf glb max ma mb c4d ztl zpr spp sbs dae usd usdz"),
    ("cad", "CAD drawings", 8.0, "dwg dxf step stp iges igs sldprt sldasm f3d ipt iam skp rvt ifc"),
    ("print3d", "3D print files", 6.0, "stl 3mf gcode"),
    ("font", "fonts", 0.3, "ttf otf woff woff2"),
    ("video", "videos", 700.0, "mp4 mkv avi mov webm wmv flv m4v mpg mpeg"),
    ("videoproj", "video projects", 3.0, "prproj aep drp veg kdenlive mlt camproj osp pds wfp fcpxml"),
    ("subtitle", "subtitle files", 0.05, "srt ass ssa vtt sub"),
    ("audio", "songs", 7.0, "mp3 m4a aac ogg opus wma"),
    ("lossless", "lossless songs", 35.0, "flac ape alac dsf dff aiff aif wv"),
    ("wav", "WAV sounds", 12.0, "wav"),
    ("daw", "music projects", 5.0, "flp als logicx ptx rpp cpr reason aup3 aup mmpz band song bwproject"),
    ("synth", "MIDI files and synth presets", 0.3, "mid midi sf2 sfz nki fxp fxb vstpreset nmsv"),
    ("sheetmusic", "scores and tabs", 0.2, "mscz mscx gp gp3 gp4 gp5 sib musicxml ly ptb tg"),
    ("playlist", "playlists", 0.01, "m3u m3u8 pls cue nml"),
    ("ebook", "e-books", 3.0, "epub mobi azw3 azw fb2 djvu"),
    ("comic", "comic archives", 80.0, "cbz cbr"),
    ("pdf", "PDF files", 2.5, "pdf"),
    ("worddoc", "text documents", 0.3, "doc docx odt rtf pages"),
    ("sheet", "spreadsheets", 0.4, "xls xlsx xlsm ods numbers"),
    ("slides", "presentations", 6.0, "ppt pptx odp key"),
    ("text", "plain text files", 0.01, "txt"),
    ("markdown", "Markdown notes", 0.01, "md mdx org rst canvas"),
    ("latex", "LaTeX files", 0.03, "tex bib sty cls"),
    ("writing", "manuscripts", 1.0, "scriv fdx fountain celtx"),
    ("finance", "accounting files", 1.0, "qfx ofx qbo qbw qif gnucash txf"),
    ("trading", "trading scripts", 0.05, "mq4 mq5 ex4 ex5 pine"),
    ("crypto", "crypto wallet files", 1.0, "wallet"),
    ("security", "security tool files", 5.0, "pcap pcapng cap hccapx ovpn nse yar yara kdbx gnmap"),
    ("key", "keys and certificates", 0.005, "pem ppk pub gpg asc crt cer pfx p12"),
    ("log", "log files", 1.0, "log"),
    ("database", "databases", 40.0, "db sqlite sqlite3 mdb accdb dump"),
    ("backup", "backup files", 200.0, "bak old bkp backup tib"),
    ("email", "mail files", 30.0, "pst ost eml msg mbox"),
    ("shortcut", "shortcuts", 0.002, "lnk url"),
    ("partial", "unfinished downloads", 150.0, "tmp crdownload part"),
    ("electronics", "electronics files", 0.3, "ino hex kicad_pcb kicad_sch sch brd gbr fzz"),
    ("gps", "GPS tracks", 0.5, "gpx kml kmz fit tcx geojson shp"),
    ("anki", "flashcard decks", 20.0, "apkg anki2 colpkg"),
    ("chess", "chess games", 0.5, "pgn"),
    ("astro", "astronomy pictures", 30.0, "fits fts ser"),
    ("bio", "science data files", 50.0, "fasta fastq fa sdf bam vcf"),
    # groups that the scanner finds from the name, not the extension
    ("dup", "copies of files", 2.0, ""),
    ("screenshot", "screenshots", 0.8, ""),
    ("camera", "pictures from a phone or camera", 4.0, ""),
    ("episode", "numbered episodes", 600.0, ""),
    ("app_install", "program folders", 0.0, ""),
    ("game_install", "games", 0.0, ""),
]

# Exact file names (lower case) that put a file in a group. They win over the extension.
EXACT_FILES = {
    "ai_agent": "claude.md agents.md gemini.md .cursorrules .windsurfrules .clinerules copilot-instructions.md "
                "claude.local.md .aider.conf.yml llms.txt",
    "lock": "package-lock.json yarn.lock pnpm-lock.yaml cargo.lock poetry.lock go.sum composer.lock gemfile.lock uv.lock "
            "bun.lockb",
    "oss_meta": "license license.md license.txt contributing.md changelog.md code_of_conduct.md security.md "
                "codeowners funding.yml",
    "build_meta": "makefile cmakelists.txt package.json cargo.toml pyproject.toml requirements.txt go.mod .gitignore "
                  "build.gradle pom.xml tsconfig.json setup.py meson.build",
    "infra": "dockerfile docker-compose.yml docker-compose.yaml compose.yaml compose.yml jenkinsfile .gitlab-ci.yml "
             "vagrantfile ansible.cfg chart.yaml kustomization.yaml",
    "dotfile": ".bashrc .zshrc .vimrc init.lua init.vim .tmux.conf config.fish starship.toml .gitconfig "
               "alacritty.toml kitty.conf .wezterm.lua .inputrc",
    "crypto": "wallet.dat keystore.json seed.txt",
}

# Folder names (lower case) that the scanner counts in a group and does not read.
COUNTED_DIRS = {
    "dep_dir": "node_modules venv .venv env site-packages vendor .gradle .m2 packages bower_components .tox "
               "__pycache__ .cargo target .next .nuxt",
    "ai_agent": ".claude .cursor .windsurf .aider .codex .continue",
}

# --------------------------------------------------------------------------------------------------------
# Name lexicons: words in file names and folder names.
# --------------------------------------------------------------------------------------------------------
LEX = {
    "code": "src lib utils util index main app test tests spec config build dist core common helper helpers types api "
            "server client module scripts tools bin include docs examples",
    "web": "components pages routes hooks styles layout navbar footer login dashboard assets public static frontend "
           "backend next vite webpack tailwind react",
    "sys": "kernel driver alloc mutex thread socket parser lexer compiler linker bootloader firmware asm syscall",
    "gamedev": "sprites sprite tileset tilemap prefab scenes scene shaders levels level player enemy collision physics "
               "gamejam jam",
    "mobile": "android ios activity fragment gradle xcode flutter widget manifest",
    "data": "dataset datasets analysis notebook notebooks regression cleaned eda plots figures kaggle pandas results "
            "experiment",
    "ml": "train training checkpoint checkpoints model models weights epoch finetune embeddings tokenizer inference "
          "eval llm gpt diffusion",
    "vibe": "claude cursor copilot prompt prompts agents agent mcp chatgpt windsurf lovable bolt handoff vibe openai "
            "anthropic",
    "oss": "contributing changelog license release releases roadmap governance maintainers",
    "devops": "docker kubernetes k8s helm terraform ansible deploy deployment pipeline nginx grafana prometheus "
              "jenkins staging prod",
    "skid": "hack hacks cheat cheats crack cracked keygen injector aimbot ddos booter grabber stealer spoofer bypass "
            "rat loader trainer",
    "sec": "ctf writeup writeups pentest exploit exploits payload payloads wordlist wordlists rockyou recon nmap burp "
           "metasploit pwn reversing malware shellcode htb tryhackme oscp vuln cve",
    "sysadmin": "backup backups inventory servers hosts network firewall vpn dhcp dns users gpo logs audit patch "
                "cisco switch router",
    "hardware": "arduino esp32 raspberry pcb schematic gerber sensor stm32 soldering breadboard datasheet",
    "ricer": "dotfiles rice themes theme polybar neovim nvim i3 hyprland rainmeter catppuccin gruvbox dracula",
    "homelab": "proxmox truenas unraid pihole plex jellyfin homeassistant nas vm vms homelab",
    "distro": "ubuntu debian arch fedora mint manjaro kali nixos linux live amd64 x86_64",
    "art": "sketch sketches wip lineart commission commissions oc ref refs reference drawing painting illustration "
           "fanart brush brushes palette character concept",
    "design": "logo logos brand branding mockup mockups flyer poster banner brochure typography template templates "
              "kit icon icons",
    "3d": "render renders texture textures material materials rig rigged sculpt hdri blender mesh uv animation bake",
    "photo": "raw edited edits lightroom shoot portrait portraits landscape export presets canon nikon sony",
    "videoedit": "footage broll intro outro premiere davinci timeline sequence proxy lut luts vlog",
    "creator": "youtube thumbnail thumbnails channel stream obs overlay overlays twitch tiktok shorts reel reels "
               "sponsor emotes clips highlights",
    "podcast": "podcast episode interview guest audacity shownotes rss",
    "musicplay": "guitar piano drums bass tab tabs chords lyrics setlist rehearsal band gig cover demo demos song "
                 "songs recording take",
    "production": "beat beats mix master mixdown stems bounce bpm sample samples kick snare hihat 808 loop loops vst "
                  "serum drumkit instrumental remix",
    "dj": "sets mixtape tracklist rekordbox serato traktor crate bootleg mashup transitions",
    "audiophile": "flac 24bit 96khz 192khz hires dsd vinyl rip remaster lossless sacd",
    "musiccollect": "album albums discography greatest hits ost soundtrack deluxe feat single artist various "
                    "compilation",
    "writing": "chapter draft novel manuscript story stories outline plot poem poems poetry screenplay script essay "
               "blog revision synopsis worldbuilding",
    "fonts": "font fonts typeface serif sans bold italic regular light",
    "maker": "print prints printable cura prusa ender benchy thingiverse nozzle filament bracket mount enclosure",
    "cad": "assembly drawings part parts floorplan plan elevation section revit autocad solidworks tolerance",
    "student": "homework assignment assignments lecture lectures semester syllabus exam exams quiz lab midterm "
               "coursework class university college worksheet",
    "research": "paper papers thesis dissertation arxiv journal review reviewer citation citations bibliography "
                "supplementary grant proposal conference abstract",
    "teacher": "lesson lessons grading gradebook rubric curriculum worksheets answer attendance students",
    "office": "meeting minutes agenda report quarterly presentation memo policy onboarding hr timesheet schedule "
              "kpi deck stakeholder",
    "accounting": "invoice invoices receipt receipts tax taxes ledger payroll expense expenses statement statements "
                  "balance gst vat fiscal reconciliation",
    "sheets": "tracker budget forecast pivot macro",
    "paperwork": "scan scanned form forms application certificate passport insurance contract lease bill bills "
                 "letter signed",
    "job": "resume cv portfolio offer linkedin references",
    "freelance": "client clients quote estimate deliverables brief retainer",
    "books": "book books author edition volume epub library calibre series trilogy",
    "manga": "manga vol scanlation doujin webtoon manhwa",
    "notes": "notes journal daily vault obsidian zettelkasten inbox ideas todo diary",
    "language": "vocabulary vocab grammar kanji hiragana duolingo flashcards anki jlpt spanish french german "
                "japanese korean hsk",
    "tv": "s01 s02 s03 season 720p web webrip hdtv complete netflix amzn x264 h264",
    "movies": "1080p 2160p 4k bluray brrip remux x265 hevc hdr dts atmos yify yts rarbg extended",
    "anime": "anime subsplease erai horriblesubs judas bd dual ova amv waifu nyaa batch",
    "gaming": "game games save saves steam epic gog launcher settings",
    "compet": "valorant csgo cs2 league fortnite apex overwatch dota crosshair autoexec replay ranked scrim",
    "mods": "mod mods modpack skyrim fallout nexus loadorder pack enb reshade forge fabric optifine plugin sims",
    "emu": "rom roms emulator emulators dolphin pcsx2 retroarch bios nintendo snes gba n64 psx ps2 gamecube switch "
           "yuzu ryujinx cemu mame",
    "minecraft": "minecraft world worlds resourcepack shaderpack skin skins spigot bukkit datapack",
    "memes": "meme memes funny lol lmao cursed reaction pepe wojak shitpost dank cringe based",
    "nsfw": "nsfw porn xxx hentai onlyfans r34 rule34 lewd nude nudes jav brazzers pornhub xvideos fap goon",
    "pirate": "repack fitgirl dodi codex skidrow cpy activator kms torrent torrents nfo proper scene",
    "hoard": "archive archives old misc stuff sorted unsorted dump mirror collection",
    "download": "setup installer install download downloads unconfirmed x64 win64 portable offline",
    "dupwords": "copy final final2 v2 v3 new latest updated revised fixed real",
    "neat": "projects areas resources personal work admin",
    "crypto": "wallet seed bitcoin btc eth ethereum solana metamask ledger binance coinbase nft airdrop defi mining "
              "miner token presale",
    "trading": "trading trades stocks options forex chart charts backtest strategy indicator dividends broker "
               "watchlist",
    "travel": "trip itinerary boarding pass ticket tickets flight hotel booking visa vacation travel",
    "fitness": "workout run ride strava garmin gym routine program meal macros marathon",
    "family": "family kids birthday christmas wedding holiday baby grandma mom dad school party",
    "cooking": "recipe recipes dinner cake bread sauce chicken menu cookbook",
    "astro": "m31 m42 nebula galaxy stack stacked lights darks flats bias telescope astro",
    "tabletop": "dnd campaign dungeon homebrew pathfinder session battlemap tokens 5e",
    "chess": "chess opening openings lichess repertoire endgame tactics",
    "aiart": "comfyui automatic1111 stable sdxl lora loras outputs txt2img img2img controlnet midjourney upscaled",
    "courses": "course courses udemy coursera tutorial tutorials module masterclass bootcamp",
    "wallpaper": "wallpaper wallpapers 1920x1080 3840x2160 background backgrounds uhd",
}

# Words that all persons have in some names. They get more background hits in the data set.
COMMON_WORDS = ("new final copy old backup download downloads setup install installer work personal notes scan report "
                "main app test config build src lib docs index game games save book letter form bill plan part parts "
                "x64 mix master set single cover light regular bold school family class project final2 v2 real "
                "program run ride library series volume vol web switch session review paper papers theme icon "
                "icons template templates assets public static common core util utils tools bin include examples "
                "sample samples model models results export settings reference ref references application "
                "statement statements schedule presentation contract client users logs network").split()

# --------------------------------------------------------------------------------------------------------
# Commit lexicons: words in the commit subjects of the user.
# --------------------------------------------------------------------------------------------------------
CLEX = {
    "generic": "fix add update remove refactor implement change improve cleanup support handle bug feature test tests "
               "docs merge initial commit",
    "lazy": "wip stuff asdf tmp temp idk changes fixes again more minor small oops lol pls work final done",
    "conv": "feat chore refactor ci build perf style",
    "vibe": "claude generated cursor copilot ai agent prompt plan handoff tasks milestone review session",
    "oss": "pull request release bump version changelog dependabot contributors revert backport deprecate",
    "web": "component page css layout responsive button navbar api endpoint route form ui frontend",
    "sys": "memory leak overflow buffer pointer race deadlock allocator kernel driver syscall undefined optimize simd",
    "game": "player enemy level sprite collision physics animation shader scene spawn gameplay menu",
    "data": "notebook analysis plot dataset model training experiment results metrics accuracy",
    "ml": "train checkpoint epoch loss lr batch gpu finetune eval tokenizer",
    "devops": "deploy pipeline docker helm terraform k8s config env secrets rollback staging prod",
    "mobile": "android ios screen navigation gradle apk crash permission",
    "sec": "exploit poc cve payload bypass writeup challenge solve",
    "hw": "firmware pin sensor board pwm i2c spi uart",
    "dot": "dotfiles theme keybind nvim zsh alias",
    "student": "assignment homework lab project submission report hw",
    "writing": "chapter draft typo paper thesis section figure",
    "skid": "cheat hack injector aimbot undetected",
}

# --------------------------------------------------------------------------------------------------------
# App lexicons: programs, as phrases of lower-case words in the name of a Start menu shortcut or a
# Program Files folder. Phrases are separated with "|".
# --------------------------------------------------------------------------------------------------------
APPS = {
    "base": "google chrome|firefox|microsoft edge|brave|opera|spotify|whatsapp|telegram|discord|zoom|7-zip|winrar|"
            "notepad++",
    "dev": "visual studio code|visual studio|git|github desktop|jetbrains|pycharm|intellij|clion|rider|webstorm|"
           "sublime text|neovim|docker desktop|postman|cmake|python|node.js|windows terminal|android studio|wsl",
    "vibe": "cursor|claude|windsurf|chatgpt|codex|ollama|lm studio|zed|antigravity",
    "game": "steam|epic games launcher|gog galaxy|battle.net|riot client|ea app|ubisoft connect|xbox|"
            "geforce experience|msi afterburner|overwolf",
    "gamedev": "unity hub|unity|unreal engine|godot|gamemaker|rpg maker|aseprite|tiled",
    "mod": "vortex|mod organizer|curseforge|modrinth|prism launcher|r2modman|thunderstore",
    "emu": "dolphin|pcsx2|retroarch|yuzu|ryujinx|cemu|rpcs3|duckstation|mgba|ppsspp|desmume|citra|mame",
    "mc": "minecraft launcher|minecraft|tlauncher|lunar client|badlion client",
    "art": "krita|clip studio paint|paint tool sai|adobe photoshop|medibang|firealpaca|gimp|wacom|huion",
    "design": "adobe illustrator|figma|affinity designer|affinity publisher|adobe indesign|coreldraw|inkscape|canva",
    "3d": "blender|maya|3ds max|zbrush|substance 3d painter|cinema 4d|houdini|marvelous designer",
    "photo": "adobe lightroom|capture one|darktable|dxo photolab|luminar|affinity photo|rawtherapee",
    "video": "adobe premiere pro|davinci resolve|adobe after effects|vegas pro|capcut|kdenlive|shotcut|filmora|"
             "handbrake",
    "creator": "obs studio|streamlabs|stream deck|vtube studio|nvidia broadcast",
    "music": "fl studio|ableton live|reaper|cubase|studio one|pro tools|bitwig studio|guitar pro|musescore|audacity|"
             "native instruments|kontakt|focusrite|asio4all",
    "dj": "rekordbox|serato dj|traktor|virtualdj|mixxx",
    "audiophile": "foobar2000|musicbee|roon|aimp|dbpoweramp|exact audio copy|mp3tag|tidal|qobuz|equalizer apo",
    "media": "vlc media player|mpv|mpc-hc|plex|jellyfin|kodi|stremio|netflix|prime video|disney+|crunchyroll|"
             "potplayer",
    "torrent": "qbittorrent|utorrent|bittorrent|deluge|transmission|jdownloader|internet download manager|soulseek",
    "office": "word|excel|powerpoint|outlook|onenote|microsoft teams|libreoffice|slack|adobe acrobat|webex",
    "finance": "quickbooks|tally|sage|turbotax|quicken|gnucash",
    "trading": "metatrader|tradingview|thinkorswim|trader workstation|ninjatrader",
    "crypto": "ledger live|exodus|electrum|trezor suite|bitcoin core|nicehash|binance|phantom",
    "sec": "wireshark|nmap|burp suite|ghidra|ida|x64dbg|hashcat|process hacker|hxd",
    "sysadmin": "putty|winscp|remote desktop|sysinternals|mremoteng|veeam|teamviewer|anydesk|advanced ip scanner",
    "cad": "autocad|solidworks|fusion 360|autodesk fusion|freecad|sketchup|revit|kicad|autodesk inventor",
    "maker": "ultimaker cura|prusaslicer|orcaslicer|bambu studio|arduino ide|fritzing|platformio",
    "read": "calibre|kindle|sumatrapdf|kobo|cdisplayex",
    "notes": "obsidian|notion|logseq|evernote|joplin|anki",
    "research": "zotero|mendeley|matlab|rstudio|spss|texstudio|miktex|origin|jupyter|anaconda",
    "write": "scrivener|final draft|grammarly",
    "ai": "comfyui|stability matrix|invokeai|fooocus|topaz photo ai",
    "chess": "chessbase|arena chess|scid|fritz",
    "astro": "stellarium|pixinsight|deepskystacker|sharpcap|siril",
    "tabletop": "foundry virtual tabletop|tabletop simulator|dungeondraft",
    "fitness": "garmin express|zwift|goldencheetah",
    "ricer": "rainmeter|wallpaper engine|powertoys|autohotkey|translucenttb|komorebi|glazewm|lively wallpaper",
    "homelab": "virtualbox|vmware workstation|tailscale|wireguard|balenaetcher|rufus|ventoy",
    "cheat": "cheat engine|wemod|extreme injector",
}

# --------------------------------------------------------------------------------------------------------
# Scalars: id, label for the evidence lines ("" = not shown).
# The C scanner and dataset.py write the same raw value. persona_features() makes the input from it.
# --------------------------------------------------------------------------------------------------------
SCALARS = [
    ("files", "files"),                 # all files that the scan counted
    ("bytes", ""),                      # their size
    ("dirs", "folders"),                # all folders that the scan read
    ("depth", ""),                      # mean depth of a file below a scan root
    ("desktop", "items on the desktop"),
    ("downloads", "items in Downloads"),
    ("flat", ""),                       # share of files directly in a known folder (0..1)
    ("old", ""),                        # share of files that are older than 5 years (0..1)
    ("recent", ""),                     # share of files of the last 30 days (0..1)
    ("dated", ""),                      # share of folders with a date in the name (0..1)
    ("repos", "Git repositories"),
    ("commits", "commits"),             # commits of the user in the repositories that were read
    ("own", ""),                        # share of the commits that the user made (0..1)
    ("ai", "of the commits name a coding tool as co-author"),          # 0..1, shown as percent
    ("conv", "of the commits use the conventional format"),  # 0..1
    ("merge", ""),                      # share of merge commits (0..1)
    ("lazy", "of the commit subjects have one or two words"),  # 0..1
    ("subjlen", ""),                    # mean length of a subject in characters
    ("night", "of the commits were made at night"),          # 0..1, midnight to 5 a.m.
    ("weekend", ""),                    # 0..1
    ("watched", "videos in the watch history"),
    ("watchdone", ""),                  # share of them that were played to the end (0..1)
    ("games", "installed games"),
    ("apps", "installed programs"),
    ("videomb", ""),                    # mean size of a video in MB
    ("drives", ""),                     # drives that the scan read
    ("tests", ""),                      # test files for each code file (0..1)
    ("projects", "software projects"),  # repositories of the user, and folders with a build file and later changes
    ("codedays", "days with changes to code in the last year"),
    ("commitdays", "days with commits in the last year"),
]

# --------------------------------------------------------------------------------------------------------
# Titles.
# --------------------------------------------------------------------------------------------------------
TITLES = []


def T(tid, name, blurb, groups=None, lex=None, apps=None, git=None, scal=None, clex=None, rude=False, freq=1.0):
    TITLES.append(dict(id=tid, name=name, blurb=blurb, groups=groups or {}, lex=lex or {}, apps=apps or {},
                       git=git, scal=scal or {}, clex=clex or {}, rude=rude, freq=freq))


def G(repos, commits, ai=0.02, conv=0.1, merge=0.05, lazy=0.15, subjlen=38, night=0.08, weekend=0.25, own=0.8):
    return dict(repos=repos, commits=commits, ai=ai, conv=conv, merge=merge, lazy=lazy, subjlen=subjlen, night=night,
                weekend=weekend, own=own)


# ---- code and technology ---------------------------------------------------------------------------------
T("programmer", "Programmer", "You write code, and you write it yourself.",
  groups=dict(c_cpp=900, python=700, js_ts=500, java=300, csharp=200, config=900, build_meta=60, binary=1500, dep_dir=25,
              shell=60, markdown=120, text=150, lock=12, sql=20, log=60),
  lex=dict(code=2500), apps=dict(dev=0.5), git=G(18, 220),
  clex=dict(generic=1.0), scal=dict(tests=0.12), freq=1.6)
T("prototyper", "Prototyper", "A new app every week, and most of its code comes from a tool.",
  groups=dict(ai_agent=22, js_ts=1400, python=500, web=300, config=700, markdown=260, lock=16, dep_dir=30, build_meta=45,
              text=60),
  lex=dict(vibe=220, code=1500, web=500), apps=dict(vibe=0.55, dev=0.3),
  git=G(30, 260, ai=0.55, conv=0.35, lazy=0.08, subjlen=58, night=0.16, weekend=0.32, own=0.95),
  clex=dict(vibe=0.5, generic=0.9, conv=0.3), scal=dict(tests=0.05), freq=1.5)
T("webdev", "Web developer", "Components, pages and one more JavaScript framework.",
  groups=dict(js_ts=2600, web=1400, config=900, lock=22, dep_dir=45, build_meta=60, png=400, vector=160, markdown=90,
              php_ruby=120, sql=25),
  lex=dict(web=1800, code=1400), apps=dict(dev=0.5, design=0.12),
  git=G(22, 240, conv=0.3), clex=dict(web=0.8, generic=0.9, conv=0.25), scal=dict(tests=0.1))
T("systems", "Systems programmer", "Pointers, allocators and build files. You like the metal.",
  groups=dict(c_cpp=3200, rust=700, lowlevel=120, binary=3500, build_meta=80, shell=90, go=150, text=120, config=250),
  lex=dict(sys=420, code=2200), apps=dict(dev=0.5, sec=0.08),
  git=G(14, 420, conv=0.12, lazy=0.06, subjlen=52), clex=dict(sys=0.7, generic=1.0), scal=dict(tests=0.15))
T("gamedev", "Game developer", "You make games. Some of them are complete.",
  groups=dict(gameengine=2600, csharp=900, c_cpp=400, shader=140, png=3200, wav=600, model3d=350, lua=120, artproj=60,
              audio=120, config=500, binary=900),
  lex=dict(gamedev=900, code=700, **{"3d": 150}), apps=dict(gamedev=0.55, dev=0.4, art=0.12, **{"3d": 0.2}),
  git=G(9, 260, lazy=0.25), clex=dict(game=0.8, generic=0.9), scal=dict(games=25))
T("mobiledev", "Mobile developer", "Apps for phones, and many build tools.",
  groups=dict(mobile=900, java=1400, js_ts=500, config=900, png=900, build_meta=50, dep_dir=18, lock=10, binary=700),
  lex=dict(mobile=700, code=1200), apps=dict(dev=0.6),
  git=G(11, 260, conv=0.2), clex=dict(mobile=0.7, generic=0.9), scal=dict(tests=0.08))
T("datasci", "Data scientist", "Notebooks, CSV files and a plot for each question.",
  groups=dict(notebook=380, dataset=1400, python=600, stats=160, sql=90, sheet=140, pdf=260, png=700, config=150),
  lex=dict(data=900, code=300), apps=dict(research=0.4, dev=0.35),
  git=G(8, 110, lazy=0.25), clex=dict(data=0.8, generic=0.8), scal=dict(tests=0.03))
T("mltinker", "ML tinkerer", "Checkpoints, GPUs and models that are larger than your games.",
  groups=dict(model=160, python=900, notebook=140, dataset=500, config=420, shell=60, log=220, png=400, dep_dir=14),
  lex=dict(ml=800, data=200, code=500), apps=dict(dev=0.45, vibe=0.25, research=0.2, ai=0.1),
  git=G(10, 140, lazy=0.22, night=0.15), clex=dict(ml=0.8, data=0.3, generic=0.8), scal=dict(tests=0.03))
T("maintainer", "Open source maintainer", "You merge pull requests and write release notes.",
  groups=dict(oss_meta=140, build_meta=160, markdown=700, c_cpp=900, python=800, rust=400, go=300, js_ts=600, config=900,
              shell=120, infra=40, lock=30, key=14),
  lex=dict(oss=500, code=2800), apps=dict(dev=0.6),
  git=G(45, 700, conv=0.45, merge=0.28, lazy=0.03, subjlen=55, own=0.45), clex=dict(oss=0.8, generic=1.0, conv=0.4),
  scal=dict(tests=0.3))
T("devops", "DevOps engineer", "YAML is your programming language.",
  groups=dict(infra=420, config=2600, shell=520, go=220, python=260, key=45, log=320, markdown=160, build_meta=50),
  lex=dict(devops=900, code=600), apps=dict(dev=0.5, sysadmin=0.3, homelab=0.2),
  git=G(26, 300, conv=0.35, subjlen=48), clex=dict(devops=0.9, generic=0.8, conv=0.3))
T("scriptkiddie", "Script kiddie", "You download tools that other persons wrote.",
  groups=dict(exe=420, archive=380, python=120, shell=90, text=260, binary=600, lua=60, config=140),
  lex=dict(skid=420, download=180, compet=80), apps=dict(cheat=0.5, sec=0.12, game=0.4, torrent=0.2),
  git=G(2, 14, lazy=0.6, subjlen=14, night=0.3), clex=dict(skid=0.5, lazy=0.9), scal=dict(games=30, downloads=600),
  rude=True, freq=0.8)
T("hacker", "Hacker", "Captures, word lists and write-ups. You do security work.",
  groups=dict(security=320, python=520, shell=260, text=600, c_cpp=160, key=60, diskimage=14, markdown=220, binary=400,
              lowlevel=40, archive=160),
  lex=dict(sec=900, code=300), apps=dict(sec=0.5, homelab=0.3, dev=0.3),
  git=G(9, 70, lazy=0.3, night=0.25), clex=dict(sec=0.7, generic=0.7))
T("sysadmin", "Sysadmin", "Scripts, logs and backups. You keep the machines alive.",
  groups=dict(shell=900, log=1200, config=900, key=50, backup=160, diskimage=20, sheet=90, text=420, exe=160, pdf=180),
  lex=dict(sysadmin=800), apps=dict(sysadmin=0.5, homelab=0.25, office=0.3),
  git=G(3, 60, lazy=0.3), clex=dict(devops=0.3, generic=0.8), scal=dict(old=0.3))
T("hardware", "Hardware tinkerer", "Sketches for boards, and a soldering iron near the keyboard.",
  groups=dict(electronics=420, c_cpp=420, print3d=60, pdf=320, python=90, cad=40, lowlevel=30, png=200),
  lex=dict(hardware=600, maker=60), apps=dict(maker=0.5, cad=0.25, dev=0.3),
  git=G(5, 60, lazy=0.3), clex=dict(hw=0.8, generic=0.7))
T("ricer", "Ricer", "Your desktop looks better than your code.",
  groups=dict(dotfile=90, config=900, shell=220, lua=160, png=600, photo=300, font=220, markdown=40),
  lex=dict(ricer=420, wallpaper=260), apps=dict(ricer=0.5, dev=0.3),
  git=G(3, 160, lazy=0.35, night=0.2), clex=dict(dot=0.8, lazy=0.4, generic=0.5))
T("homelabber", "Homelabber", "A server in the cupboard, and services for a family of four hundred.",
  groups=dict(diskimage=60, infra=120, config=900, shell=160, backup=120, key=30, log=260, video=400, markdown=60),
  lex=dict(homelab=420, devops=160, distro=60), apps=dict(homelab=0.5, sysadmin=0.3, media=0.3),
  git=G(3, 90, lazy=0.3), clex=dict(devops=0.6, generic=0.6))
T("distrohopper", "Distro hopper", "A new Linux each month. Windows stays for the games.",
  groups=dict(diskimage=45, shell=120, dotfile=30, config=260, torrent=25, text=60),
  lex=dict(distro=260, ricer=60), apps=dict(homelab=0.5, ricer=0.15, dev=0.2),
  git=G(1, 40, lazy=0.4), clex=dict(dot=0.6, lazy=0.4), freq=0.7)

# ---- creative work -------------------------------------------------------------------------------------------
T("artist", "Artist", "Layers, brushes and a folder of references.",
  groups=dict(artproj=900, png=2600, photo=1400, memeimg=160, pdf=40, vector=60),
  lex=dict(art=1200), apps=dict(art=0.55, design=0.1), freq=1.3)
T("designer", "Graphic designer", "Logos, mock-ups and 400 fonts.",
  groups=dict(vector=1400, artproj=420, font=900, pdf=700, png=1800, photo=900),
  lex=dict(design=1100, fonts=420, freelance=80), apps=dict(design=0.55, art=0.25))
T("artist3d", "3D artist", "Models, textures and renders that take all night.",
  groups=dict(model3d=1400, png=3200, photo=1200, artproj=120, video=60, print3d=40),
  lex={"3d": 1300}, apps={"3d": 0.55, "art": 0.15})
T("photographer", "Photographer", "RAW files by the thousand, and one good picture in each hundred.",
  groups=dict(rawphoto=14000, photo=22000, camera=18000, artproj=120, video=160),
  lex=dict(photo=900, family=60), apps=dict(photo=0.55, art=0.2), scal=dict(dated=0.3))
T("videoeditor", "Video editor", "Footage, projects, and exports named final_v7.",
  groups=dict(videoproj=260, video=2200, wav=420, audio=260, png=700, photo=400, subtitle=40),
  lex=dict(videoedit=800, dupwords=160), apps=dict(video=0.6, creator=0.15, art=0.15), scal=dict(videomb=900))
T("creator", "Content creator", "Thumbnails, overlays and clips for the channel.",
  groups=dict(video=1400, png=1800, videoproj=90, artproj=160, audio=160, wav=120, memeimg=160),
  lex=dict(creator=900, videoedit=200), apps=dict(creator=0.6, video=0.35, game=0.25, art=0.15), scal=dict(videomb=500))
T("podcaster", "Podcaster", "Episodes, guests and long recordings of persons who talk.",
  groups=dict(wav=600, audio=900, daw=120, text=160, worddoc=90, png=120),
  lex=dict(podcast=600), apps=dict(music=0.3, creator=0.25), freq=0.6)
T("musician", "Musician", "Tabs, scores and recordings of take 14.",
  groups=dict(sheetmusic=700, pdf=600, audio=900, wav=420, synth=160, daw=60, video=80),
  lex=dict(musicplay=1000), apps=dict(music=0.45), freq=1.2)
T("beatmaker", "Beat maker", "Projects, sample packs and 3,000 kick drums.",
  groups=dict(daw=700, wav=16000, synth=1400, audio=600, lossless=60),
  lex=dict(production=3200), apps=dict(music=0.6), freq=1.2)
T("dj", "DJ", "Crates, sets and a library sorted by BPM.",
  groups=dict(audio=9000, lossless=900, wav=900, playlist=260, video=40),
  lex=dict(dj=500, production=260, musiccollect=200), apps=dict(dj=0.6, music=0.15))
T("audiophile", "Audiophile", "Lossless files only. You can hear the difference.",
  groups=dict(lossless=16000, playlist=700, audio=400, photo=1200, log=260, text=160),
  lex=dict(audiophile=900, musiccollect=1400), apps=dict(audiophile=0.6))
T("writer", "Writer", "Drafts, chapters and a novel that is nearly complete.",
  groups=dict(worddoc=1400, writing=120, text=600, markdown=420, pdf=260, ebook=120),
  lex=dict(writing=1000, dupwords=120), apps=dict(write=0.5, notes=0.25, office=0.4))
T("fontcollector", "Font collector", "One more typeface cannot hurt.",
  groups=dict(font=9000, archive=260, vector=60, pdf=40), lex=dict(fonts=3200, design=80), apps=dict(design=0.25),
  freq=0.6)
T("maker", "Maker", "The printer runs now. The models wait in the queue.",
  groups=dict(print3d=1600, cad=260, model3d=160, photo=300, electronics=40, archive=120),
  lex=dict(maker=800, cad=120, hardware=60), apps=dict(maker=0.6, cad=0.35, **{"3d": 0.15}))
T("cadengineer", "CAD engineer", "Assemblies, drawings and tolerances.",
  groups=dict(cad=3200, pdf=1400, sheet=260, model3d=120, print3d=60, worddoc=160),
  lex=dict(cad=1100, office=80), apps=dict(cad=0.6, office=0.4))
T("genartist", "Generative artist", "Thousands of generated pictures, and the models that made them.",
  groups=dict(png=16000, model=90, config=260, memeimg=600, photo=900, text=260),
  lex=dict(aiart=1400, ml=80), apps=dict(ai=0.5, vibe=0.2, art=0.15), freq=0.8)

# ---- study and work ------------------------------------------------------------------------------------------
T("student", "Student", "Lectures, homework and a deadline at midnight.",
  groups=dict(pdf=1400, slides=420, worddoc=520, sheet=60, text=120, anki=6, notebook=20, python=60, latex=30, photo=300),
  lex=dict(student=1300, courses=60), apps=dict(office=0.5, notes=0.3, research=0.12),
  git=G(2, 30, lazy=0.45, subjlen=20, night=0.3), clex=dict(student=0.8, lazy=0.6), freq=1.5)
T("researcher", "Researcher", "Papers to read, papers to write and reviewer 2.",
  groups=dict(pdf=4200, latex=520, dataset=300, stats=120, slides=160, worddoc=260, bio=40, notebook=40, png=600,
              sheet=90),
  lex=dict(research=1300, data=160), apps=dict(research=0.55, office=0.35, notes=0.2),
  git=G(3, 70, lazy=0.3), clex=dict(writing=0.8, data=0.3, generic=0.5))
T("teacher", "Teacher", "Lesson plans, worksheets and a grade book.",
  groups=dict(slides=1400, worddoc=1600, pdf=1400, sheet=260, photo=300, video=60),
  lex=dict(teacher=900, student=420), apps=dict(office=0.6, notes=0.15))
T("office", "Office worker", "Reports, decks and minutes of the meeting.",
  groups=dict(worddoc=1400, sheet=900, slides=700, pdf=1600, email=40, shortcut=60),
  lex=dict(office=1100), apps=dict(office=0.75), freq=1.4)
T("accountant", "Accountant", "Invoices, ledgers and tax years.",
  groups=dict(sheet=2600, pdf=3200, finance=160, worddoc=260, dataset=160, email=30),
  lex=dict(accounting=1600, sheets=120), apps=dict(finance=0.5, office=0.7), scal=dict(dated=0.3))
T("sheetwizard", "Spreadsheet wizard", "Each problem is a spreadsheet problem.",
  groups=dict(sheet=4200, dataset=420, pdf=260, worddoc=120, slides=60),
  lex=dict(sheets=900, office=160), apps=dict(office=0.75), freq=0.7)
T("paperwork", "Paperwork warrior", "Scans, forms and a copy of each bill.",
  groups=dict(pdf=3600, photo=600, worddoc=260, sheet=60),
  lex=dict(paperwork=1500, accounting=160), apps=dict(office=0.4, read=0.15), scal=dict(dated=0.2))
T("jobhunter", "Job hunter", "Twelve versions of one resume.",
  groups=dict(worddoc=260, pdf=420, dup=60), lex=dict(job=420, dupwords=160), apps=dict(office=0.5), freq=0.7)
T("freelancer", "Freelancer", "A folder for each client, and an invoice in each folder.",
  groups=dict(pdf=1400, worddoc=420, sheet=260, archive=260, vector=120, artproj=60),
  lex=dict(freelance=900, accounting=300, design=80), apps=dict(office=0.5, design=0.15), scal=dict(dated=0.2))
T("bookworm", "Bookworm", "More books than you can read in one life.",
  groups=dict(ebook=4200, pdf=1400, comic=20, audio=120), lex=dict(books=1500), apps=dict(read=0.6))
T("mangareader", "Manga reader", "Volumes and chapters, in the correct order.",
  groups=dict(comic=3200, photo=9000, png=3000, ebook=60, archive=260),
  lex=dict(manga=1500, anime=60), apps=dict(read=0.4, media=0.2))
T("notetaker", "Note taker", "A second brain in Markdown.",
  groups=dict(markdown=5200, text=600, png=600, pdf=260, config=60),
  lex=dict(notes=1300), apps=dict(notes=0.65), scal=dict(dated=0.35))
T("languagelearner", "Language learner", "Decks, grammar tables and a streak to protect.",
  groups=dict(anki=45, pdf=600, audio=1400, text=160, ebook=60, subtitle=60, sheet=30),
  lex=dict(language=900), apps=dict(notes=0.45, media=0.2), freq=0.7)
T("coursecollector", "Course collector", "You bought the course. You will watch it one day.",
  groups=dict(video=4200, pdf=600, subtitle=900, archive=160, text=260, slides=60),
  lex=dict(courses=1400, code=120), apps=dict(media=0.4, torrent=0.2), scal=dict(videomb=90, watchdone=0.1), freq=0.7)

# ---- entertainment -------------------------------------------------------------------------------------------
T("bingewatcher", "Binge watcher", "One more episode, five times.",
  groups=dict(video=1400, episode=1300, subtitle=420), lex=dict(tv=2800),
  apps=dict(media=0.6, torrent=0.3), scal=dict(watched=320, watchdone=0.8, videomb=600), freq=1.4)
T("moviecollector", "Movie collector", "A film library with the correct posters.",
  groups=dict(video=1600, subtitle=900, photo=600, text=200), lex=dict(movies=3200),
  apps=dict(media=0.6, torrent=0.4, homelab=0.1), scal=dict(watched=60, watchdone=0.6, videomb=5200))
T("animefan", "Anime fan", "Subs, not dubs. The watch list has 300 entries.",
  groups=dict(video=2600, episode=1200, subtitle=700, photo=1200, png=1400, memeimg=260, comic=60, font=60),
  lex=dict(anime=2400, manga=160, tv=300), apps=dict(media=0.55, torrent=0.45),
  scal=dict(watched=260, watchdone=0.75, videomb=450), freq=1.2)
T("gamer", "Gamer", "The library has 200 games. You play three of them.",
  groups=dict(game_install=70, gamesave=260, screenshot=260, video=160, config=300, shortcut=60),
  lex=dict(gaming=700, compet=120), apps=dict(game=0.7, creator=0.08), scal=dict(games=70), freq=1.8)
T("competitive", "Competitive gamer", "Configs, crosshairs and replays to study.",
  groups=dict(gamesave=1400, config=600, video=600, game_install=12, screenshot=160),
  lex=dict(compet=900, gaming=300, creator=80), apps=dict(game=0.7, creator=0.25), scal=dict(games=12, videomb=260))
T("modder", "Modder", "The game has 400 mods and starts one time in three.",
  groups=dict(mod=3200, archive=900, config=900, text=420, game_install=25, lua=120, png=600),
  lex=dict(mods=1500, gaming=300), apps=dict(mod=0.6, game=0.6, cheat=0.1), scal=dict(games=25))
T("emulator", "Emulator fan", "Each console of your childhood, in one folder.",
  groups=dict(rom=3200, gamesave=600, archive=420, diskimage=60, png=600, config=160),
  lex=dict(emu=1500), apps=dict(emu=0.6, game=0.3))
T("minecrafter", "Minecraft builder", "Worlds, schematics and one more resource pack.",
  groups=dict(minecraft=2600, archive=260, png=900, config=420, screenshot=420, java=40, log=260),
  lex=dict(minecraft=1300, mods=300), apps=dict(mc=0.7, mod=0.3, game=0.3))
T("musiccollector", "Music collector", "Albums with tags, covers and track numbers.",
  groups=dict(audio=14000, photo=900, playlist=160, lossless=600), lex=dict(musiccollect=2600),
  apps=dict(audiophile=0.3, media=0.3, torrent=0.2), freq=1.2)
T("memecollector", "Meme collector", "A reaction picture for each occasion.",
  groups=dict(memeimg=4200, png=2600, photo=2600, video=420, screenshot=420), lex=dict(memes=1400),
  apps=dict(base=0.8), scal=dict(videomb=12))
T("gooner", "Gooner", "Clear your history. We saw the folder names.",
  groups=dict(video=2600, photo=9000, memeimg=1400, png=1600, archive=160), lex=dict(nsfw=2200),
  apps=dict(media=0.4, torrent=0.3), scal=dict(videomb=260), rude=True, freq=0.9)
T("pirate", "Pirate", "You do not buy what you can download.",
  groups=dict(torrent=700, video=900, archive=900, exe=420, diskimage=90, subtitle=260, text=420, partial=30),
  lex=dict(pirate=1400, movies=600, download=200), apps=dict(torrent=0.75, media=0.4, cheat=0.1),
  scal=dict(videomb=2200), rude=True)
T("tabletop", "Dungeon master", "Campaigns, maps and character sheets.",
  groups=dict(pdf=1800, png=1400, photo=600, worddoc=260, markdown=160, audio=160),
  lex=dict(tabletop=1100), apps=dict(tabletop=0.45, notes=0.25), freq=0.7)
T("chessplayer", "Chess player", "Openings, games and engine files.",
  groups=dict(chess=900, pdf=260, ebook=40, database=30), lex=dict(chess=700), apps=dict(chess=0.5), freq=0.5)
T("wallpapercollector", "Wallpaper collector", "A new background each day of the year.",
  groups=dict(photo=5200, png=2600, video=60), lex=dict(wallpaper=2600), apps=dict(ricer=0.4), freq=0.6)

# ---- habits ----------------------------------------------------------------------------------------------------
T("datahoarder", "Data hoarder", "You delete nothing. The drives agree.",
  groups=dict(video=9000, archive=4200, diskimage=160, photo=60000, pdf=9000, audio=22000, exe=900, backup=600,
              ebook=2600, text=4000, database=160),
  lex=dict(hoard=2600, download=260), apps=dict(torrent=0.4, homelab=0.3, media=0.4),
  scal=dict(old=0.55, drives=4, videomb=1400))
T("downloadhoarder", "Download hoarder", "Downloads is your home folder.",
  groups=dict(exe=600, archive=700, pdf=900, photo=900, partial=40, dup=420, diskimage=12, video=160, worddoc=160),
  lex=dict(download=900, dupwords=420), scal=dict(downloads=5200, flat=0.55), freq=1.3)
T("screenshothoarder", "Screenshot hoarder", "You took a screenshot of that. You never looked at it again.",
  groups=dict(screenshot=7200, png=7600), lex=dict(), scal=dict(flat=0.4), freq=0.9)
T("desktopdumper", "Desktop dumper", "The desktop holds all of it. The wallpaper is a memory.",
  groups=dict(shortcut=160, dup=120, worddoc=160, pdf=260, photo=260, archive=60, exe=60),
  lex=dict(dupwords=420), scal=dict(desktop=320, flat=0.6))
T("dupkeeper", "Copy keeper", "final, final2 and final_real_this_one.",
  groups=dict(dup=2600, worddoc=420, pdf=420, photo=900, archive=160), lex=dict(dupwords=3200), freq=0.8)
T("neatfreak", "Neat freak", "Each file has a folder, and each folder has a date.",
  groups=dict(pdf=600, worddoc=300, photo=1400, sheet=120), lex=dict(neat=420),
  scal=dict(dated=0.6, desktop=2, downloads=6, flat=0.01, depth=6.5), freq=0.8)
T("archivist", "Archivist", "Backups of the backups, with the year in the name.",
  groups=dict(archive=3600, backup=1400, diskimage=40, email=60, database=90, photo=9000, pdf=2600),
  lex=dict(hoard=1400, sysadmin=120), apps=dict(homelab=0.15), scal=dict(old=0.75, dated=0.35))
T("installercollector", "Installer collector", "You keep each setup file, for safety.",
  groups=dict(exe=2200, diskimage=90, archive=900, text=160, key=20), lex=dict(download=2200, pirate=60),
  scal=dict(old=0.4), freq=0.7)
T("minimalist", "Minimalist", "A clean disk and a clear mind.",
  scal=dict(bg=0.05, desktop=1, downloads=4, apps=22, flat=0.2), freq=1.0)
T("newhere", "New here", "The disk is almost empty. Welcome.",
  scal=dict(bg=0.004, desktop=3, downloads=2, apps=8, flat=0.6, recent=0.9, old=0.0), freq=0.8)
T("casual", "Casual user", "Some photos, some documents and a browser.",
  apps=dict(base=0.7, office=0.3, media=0.25), scal=dict(bg=1.6), freq=1.6)

# ---- life ------------------------------------------------------------------------------------------------------
T("cryptobro", "Crypto bro", "To the moon. The seed phrase is in a text file.",
  groups=dict(crypto=22, dataset=160, png=900, pdf=260, sheet=120, text=160, key=20, memeimg=260),
  lex=dict(crypto=900, memes=80, trading=160), apps=dict(crypto=0.6, trading=0.25), rude=True, freq=0.8)
T("trader", "Trader", "Charts, back tests and a strategy that will work this time.",
  groups=dict(trading=420, dataset=900, sheet=600, pdf=420, png=900, screenshot=600),
  lex=dict(trading=1100, sheets=80), apps=dict(trading=0.6, office=0.4, crypto=0.12), freq=0.8)
T("traveler", "Traveler", "Boarding passes, tracks and photos of 40 airports.",
  groups=dict(gps=420, photo=16000, camera=14000, pdf=900, video=420), lex=dict(travel=1100, photo=60),
  apps=dict(photo=0.12), scal=dict(dated=0.25))
T("athlete", "Athlete", "Each run has a file. Each file has a heart rate.",
  groups=dict(gps=2600, sheet=160, pdf=160, photo=600, video=90), lex=dict(fitness=900), apps=dict(fitness=0.55),
  freq=0.7)
T("familyarchivist", "Family archivist", "Each birthday and each holiday since 2004.",
  groups=dict(photo=32000, camera=30000, video=2600, pdf=420), lex=dict(family=1600, travel=160),
  scal=dict(dated=0.4, old=0.55, videomb=180), freq=1.2)
T("homecook", "Home cook", "Recipes from four countries and one grandmother.",
  groups=dict(pdf=900, worddoc=420, photo=1400, text=160, ebook=40), lex=dict(cooking=1100), freq=0.6)
T("stargazer", "Stargazer", "Light frames, dark frames and many cold nights.",
  groups=dict(astro=4200, photo=900, rawphoto=1400, png=260, video=160), lex=dict(astro=1300),
  apps=dict(astro=0.6, photo=0.2), freq=0.5)


# The titles of persons who keep files. For these the quantity is the evidence. For all other titles the evidence is the
# work: the days on which the files changed or were opened. A large quantity alone is a download (a sample library, a
# clone, the data of a program), and it makes no title.
KEEPERS = set("minimalist newhere casual datahoarder downloadhoarder screenshothoarder desktopdumper dupkeeper neatfreak "
              "archivist installercollector fontcollector audiophile musiccollector moviecollector animefan mangareader "
              "bookworm coursecollector memecollector gooner pirate wallpapercollector familyarchivist emulator traveler "
              "bingewatcher gamer photographer genartist dj distrohopper".split())


def title_ids():
    return [t["id"] for t in TITLES]


def name_words():
    seen = []
    for words in LEX.values():
        for w in words.split():
            if w not in seen:
                seen.append(w)
    return sorted(seen)


def commit_words():
    seen = []
    for words in CLEX.values():
        for w in words.split():
            if w not in seen:
                seen.append(w)
    return sorted(seen)


def app_phrases():
    seen = []
    for phrases in APPS.values():
        for p in phrases.split("|"):
            p = p.strip()
            if p and p not in seen:
                seen.append(p)
    return sorted(seen)


def check():
    gids = [g[0] for g in GROUPS]
    assert len(gids) == len(set(gids))
    exts = {}
    for gid, _, _, e in GROUPS:
        for x in e.split():
            assert x not in exts, f"extension {x} is in {exts[x]} and {gid}"
            exts[x] = gid
    sids = [s[0] for s in SCALARS]
    for t in TITLES:
        for g in t["groups"]:
            assert g in gids, (t["id"], g)
        for l in t["lex"]:
            assert l in LEX, (t["id"], l)
        for a in t["apps"]:
            assert a in APPS, (t["id"], a)
        for c in t["clex"]:
            assert c in CLEX, (t["id"], c)
        for s in t["scal"]:
            assert s in sids or s == "bg", (t["id"], s)
    for k in EXACT_FILES:
        assert k in gids
    for k in COUNTED_DIRS:
        assert k in gids
    assert len(title_ids()) == len(set(title_ids()))
    assert KEEPERS <= set(title_ids())


if __name__ == "__main__":
    check()
    print(len(TITLES), "titles,", len(GROUPS), "groups,", len(name_words()), "name words,", len(commit_words()),
          "commit words,", len(app_phrases()), "apps,", len(SCALARS), "scalars")
