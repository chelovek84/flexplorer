# FLExplorer

A calm, fast two-pane file manager for cloud storage: **Amazon S3**, S3-compatible services (Wasabi, MinIO, Cloudflare R2, Backblaze B2, DigitalOcean Spaces, …) and **Azure Blob Storage**.

Your computer is on the left, the storage on the right, and a transfer queue runs along the bottom, much like FileZilla. There are no folder trees: you move around with breadcrumbs, the keyboard and a type-to-filter box.

Built with FLTK 1.4. It talks to S3 and Azure directly over their REST APIs (libcurl, OpenSSL, libxml2). There's no SDK and no command-line tools underneath.

## Features

- **Two sides, one gesture.** Select files and press **Enter**, double-click a file, or drag it to the other side to upload or download it. Folders go with everything inside, empty subfolders included.
- **Transfer queue.** Several files move at once (1–6, your choice). Each shows a progress bar, speed and time left, and you can pause, cancel and retry. Tabs show Queue, Failed, Finished and a Log.
- **Big files.** Files over 64 MB upload in parts (S3 multipart, Azure block blobs), so a 50 GB file works. Downloads land as a hidden `.part` file and are renamed when complete, so you never see half a file. They keep the file's server date.
- **No folder trees.** Clickable breadcrumbs show where you are; click empty space in the path bar (or press Ctrl+L) to type a path, `s3://bucket/dir` style. Back, forward and up work like a browser.
- **Find things fast.** A filter box (Ctrl+F) above each side, type-ahead (type a name to jump to it), sorting by name (natural: `file2` before `file10`), size or date.
- **Everyday file work.** Rename (F2), new folder (F7), delete (Del) on both sides. Local deletes go to the Trash, and you're asked before anything is deleted.
- **Share links.** Right-click a remote file → *Copy share link* gives a signed URL anyone can open, valid for 1 hour, 1 day or 7 days.
- **Open remote files.** Shift+Enter downloads a file to a cache and opens it in its usual app.
- **Drag in from your file manager.** Drop files from Thunar, Nautilus or Dolphin onto the remote side to upload them.
- **Site Manager.** Save your connections (Ctrl+S). *Test connection* checks the keys before you use them, and for Azure you can paste a connection string. Secrets are stored in a file only you can read, or you can choose to type them once per session.
- **Easy on the eyes.** Night, Paper and Sepia themes (the same as [FLMarkDown](../flmarkdown)), adjustable text size, and it remembers your window, split, sort order and last folders.

## Requirements

Debian / Ubuntu (24.04 or newer):

```sh
sudo apt install build-essential pkg-config libfltk1.4-dev libpango1.0-dev libcurl4-openssl-dev libssl-dev libxml2-dev
```

## Build and install

```sh
make                        # builds ./flexplorer
./flexplorer                # or: ./flexplorer ~/some/folder
sudo make install           # /usr/local, with a menu entry and icon
make PREFIX=$HOME/.local install   # or just for you, no sudo
```

`sudo make uninstall` removes it again.

## Connecting

Open the Site Manager with **Ctrl+S** (or click *Connect to a site* at the top of the right side) and add a site.

**Amazon S3:** leave *Endpoint* empty and enter the access key and secret key. The region is detected automatically, and buckets in other regions are found on their own.

**Wasabi, MinIO, R2 and other S3-compatible storage:** put the provider's endpoint in *Endpoint*, for example `https://s3.eu-central-1.wasabisys.com`, `http://localhost:9000` or `https://<account>.r2.cloudflarestorage.com`. Keep *Path-style URLs* on unless your provider says otherwise. The region is read from the endpoint when it contains one; otherwise fill it in.

**Azure Blob Storage:** paste a connection string from the Azure portal (*Storage account → Access keys*), and the account name and key fill themselves in. You can also enter the account name with either the account key or a SAS token. For the Azurite emulator, paste `UseDevelopmentStorage=true`.

**Start in** is optional: a bucket or container (and folder) to open first. Use it when your keys may only see one bucket and can't list all of them.

Press **Test connection**, then **Connect**. Next time, pick it from *File → Connect to* or the Site Manager.

### About folders

Object storage has no real folders, only names with slashes in them. FLExplorer shows those as folders. *New folder* creates an empty marker object: `name/` on S3, or a blob with `hdi_isfolder=true` on Azure, the same as Azure Storage Explorer and ADLS Gen2 use. Renaming a folder on the server means copying every file in it and deleting the originals; FLExplorer does this for you but asks first.

## Keyboard

| Key | Action |
|---|---|
| Enter / double-click | open a folder, or send a file to the other side |
| Shift+Enter | open a file in its app (remote files are downloaded first) |
| Tab | switch between the local and remote side |
| Backspace, Alt+Up | parent folder |
| Alt+Left / Alt+Right | back / forward |
| Ctrl+L | type a path, bucket or `s3://…` |
| Ctrl+F | filter the list (Esc clears it) |
| letters | jump to a name |
| Ctrl+A, Ctrl+click, Shift+click, Insert | select several |
| F2 / F5 / F7 / Delete | rename / refresh / new folder / delete |
| Ctrl+Shift+C | copy path (`s3://bucket/key`, `az://container/blob`) |
| Ctrl+H | show hidden files |
| Ctrl+P | pause / resume transfers |
| Ctrl+S | Site Manager |
| Ctrl+= / Ctrl+- / Ctrl+0 | text size |
| F1 | all shortcuts |

## Where things are stored

- Settings and sites: `~/.config/flexplorer/flexplorer.prefs`, mode 0600. Secrets are stored in it only when *Remember the secret* is on.
- Files opened from the server: `~/.cache/flexplorer/open/`, cleaned up after a day.

## How it works

```
src/s3.cpp       S3 REST client: SigV4 signing, listing, multipart upload, copy, presigned URLs
src/azure.cpp    Azure Blob REST client: Shared Key / SAS, block upload, copy, SAS links
src/http.cpp     small blocking libcurl wrapper (streams files, progress, cancel)
src/local.cpp    local folders, and helpers shared by both remotes
src/engine.cpp   worker threads: the transfer queue and background operations
src/ui.cpp       themed widgets: file list, breadcrumb bar, buttons, dialogs, icons
src/pane.cpp     one side of the window
src/panel.cpp    the transfer panel
src/sites.cpp    saved sites and the Site Manager
src/main.cpp     window, menus, actions
src/textfix.cpp  makes FLTK's text as sharp as GTK's
tests/           signing checks, backend test, GUI self-test, a fake S3 server
```

Network work never runs on the window's thread: listings, deletes and renames use background workers, and transfers have their own pool. The window stays responsive even on a slow link.

## Testing

```sh
make test       # offline: S3 signatures vs botocore (the AWS SDK), helpers, parsers
make test-gui   # opens the app and runs ~55 actions against a fake S3 server
make test-live  # every operation against real S3 / Azure, see tests/README.md
```

`make test-gui` needs a display and `python3` with `botocore`. The fake server (`tests/fake_s3.py`) checks every request's signature with botocore, so it fails the same way real S3 would.

## Limitations

- Local ↔ remote only: no remote-to-remote copies between two sites, and no local-to-local copying (use your file manager).
- A single file can be copied (renamed) on S3 only up to 5 GB, the limit of S3's CopyObject.
- No resuming of interrupted transfers. A failed transfer is retried from the start.
- Azure: block blobs only (page and append blobs are listed and downloadable, but uploads create block blobs). Microsoft Entra ID (OAuth) sign-in isn't supported; use an account key or SAS token.

## License

[MIT](LICENSE) © 2026 chelovek84
