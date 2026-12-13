# Using Sleeve Helper away from home

Sleeve Helper normally answers only on your own Wi-Fi. This page covers opening it to the internet, either from your computer at home or from a rented server.

It needs an https address. The helper doesn't do https itself; a tunnel or a web server in front of it does, and the helper refuses anything that didn't come through one.

## From a computer at home

Pick an address such as `music.example.com` and point it at port 4640 on the computer. With a Cloudflare tunnel and a domain on Cloudflare:

```sh
cloudflared tunnel login
cloudflared tunnel create sleeve
cloudflared tunnel route dns sleeve music.example.com
cloudflared tunnel run --url http://localhost:4640 sleeve
```

Then open http://localhost:4540 on that computer, find "Away from home", enter the address and choose a password.

Kindles you already paired pick up the address the next time they sync. They use the home address when it answers and the other one when it doesn't. To add a Kindle that has never been home, choose Settings → Add music → Media servers → Sleeve Helper → Enter address, then scan the code it shows.

## On a server

`host` runs the helper without the local settings page or Wi-Fi discovery.

```sh
sudo useradd --system sleeve
sudo python3 -m venv /opt/sleeve-helper
sudo /opt/sleeve-helper/bin/pip install ./server
sudo cp server/deploy/sleeve-helper.service /etc/systemd/system/
sudo systemctl enable --now sleeve-helper
sudo journalctl -u sleeve-helper
```

Change the address in the service file first. The log shows a link for setting your password, which works once. `server/deploy/Caddyfile` is a matching web server setup for [Caddy](https://caddyserver.com).

YouTube often asks rented servers to prove they aren't bots, and downloads then fail until you paste a cookies file on the settings page. A computer at home rarely has that trouble.

## Other people

There is one user unless you say otherwise. To let others in, open the Password page and turn accounts on, or start the server with `--accounts`. Each person gets their own library, services and Kindles.

Nobody can sign up on their own. You send an invite link from the People page, or print one:

```sh
sleeve-helper invite --note Sam
sleeve-helper invite --reset Sam    # a new password
```

Invited people get 5 GB each (`--quota-gb`), and the server downloads two songs at a time for them (`--workers`).

Whoever runs the server can read what is stored on it, including other people's streaming sign-ins. Only invite people who are fine with that. Sharing downloaded music may also break the law where you live or the terms of the services it came from.

## Safety

- The helper listens on 127.0.0.1, so only a proxy on the same machine reaches it. If yours runs elsewhere, use `--bind` and `--trust-proxy ADDRESS`, and keep the port closed to everyone else.
- Passwords are stored as scrypt hashes. Wrong guesses are limited.
- Remove a lost Kindle on the Kindles page. Its sign-in stops working at once.
- Away from home, a Kindle checks that it is talking to your helper before it sends its sign-in to the home address.

## Backups

Everything is in one folder. `sleeve-helper where` prints it. Stop the helper, copy the folder, and keep the copy private, since it holds your sign-ins.
