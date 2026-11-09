# dcnotes

Kevyt Markdown-muistiinpanotyökalu Linuxin päätteeseen. Vault on tavallinen kansio Markdown-tiedostoja, ja sama kansio toimii myös Obsidianissa: `[[linkit]]`, takaisinviittaukset, tagit, haku ja live-esikatselu ilman liitännäisiä.

Ohjelma on noin 222 KiB:n C-binääri, joka tarvitsee vain libc:n. Se toimii myös SSH:n yli.

```bash
make
./dcnotes ~/muistiinpanot
```

Asennus kansioon `/usr/local/bin` (muu paikka valinnalla `PREFIX=`):

```bash
sudo make install
```

Kääntämiseen tarvitaan gcc ja make. Ohjelma toimii vain Linuxissa.

## Käynnistys

```bash
dcnotes ~/muistiinpanot        # avaa vaultin, viimeksi muokattu muistiinpano ensin
dcnotes muistio.md             # avaa tiedoston; jos se on vaultissa, vault tulee mukaan
dcnotes                        # etsii vaultin nykyisestä kansiosta ylöspäin
```

Vault tunnistetaan `.obsidian`- tai `.dcnotes`-kansiosta. Ilman argumenttia etsitään myös muuttujasta `$DCNOTES_VAULT` ja asetuksesta `vault`. Kansio kelpaa vaultiksi myös ilman merkkiä, kun se annetaan argumenttina.

Tallennus on automaattinen sekunnin sisällä muutoksesta.

Vaultissa näyttö on jaettu ruutuihin: vasemmalla muistiinpanolista ja sen vieressä muistiinpano. `Alt-b` avaa kolmannen ruudun linkeille. Alle 120 sarakkeen ikkunassa näkyy yksi sivuruutu kerrallaan, ja alle 80 sarakkeessa sivuruutu täyttää ikkunan, kun siirryt siihen.

## Näppäimet

| Näppäin | Toiminto | Näppäin | Toiminto |
| --- | --- | --- | --- |
| `Alt-h` tai `F1` | Ohje ohjelman sisällä | `Ctrl-P` | Komentopaletti |
| `Ctrl-O` | Avaa muistiinpano | | |
| `Ctrl-N` | Uusi muistiinpano | `Alt-d` | Päivän muistiinpano |
| `Ctrl-]` tai `Alt-Enter` | Seuraa linkkiä | `Alt-←` `Alt-→` | Historia |
| `Ctrl-F` | Hae muistiinpanosta | `Alt-f` | Hae vaultista |
| `Alt-t` | Muistiinpanolista | `Alt-b` | Linkit ja takaisinviittaukset |
| `Alt-w` | Seuraava ruutu | `Alt-,` `Alt-.` | Kavenna, levennä ruutua |
| `Alt-o` | Outline | `Alt-g` | Naapurusto |
| `Alt-e` | Lukutila | `Alt-p` | Esikatselu / lähdeteksti |
| `Alt-r` | Nimeä | `Alt-x` | Tehtävä päälle tai pois |
| `Alt-i` `Alt-m` | Kursiivi, lihavointi | `Tab` `Shift-Tab` | Sisennys |
| `Ctrl-Z` `Ctrl-Y` | Undo, redo | `Ctrl-A` | Valitse kaikki |
| `Ctrl-C` `Ctrl-X` | Kopioi, leikkaa | `Ctrl-V` | Liitä sisäinen leikepöytä |
| `Ctrl-S` | Tallenna heti | `Ctrl-Q` | Lopeta |

`[[` avaa täydennyksen, ja `Enter` tai `Tab` hyväksyy sen. Muut toiminnot löytyvät `Ctrl-P`:llä: tagit, tehtävät, orvot, rikkinäiset linkit, linkittämättömät maininnat, mallit, roskakoriin siirto ja teeman vaihto.

Kopiointi toimii myös SSH:n yli (OSC 52, jos pääte sallii sen). Muualta liitetään päätteen omalla liittämisellä.

Vaultin haussa toimivat `tag:aihe`, `path:kansio`, `file:nimi`, `line:sana` ja `"kaksi sanaa"`. Haku ohittaa kirjainkoon.

Lukutilassa `Tab` valitsee linkin, `Enter` seuraa sitä, ja `Alt-e` palaa muokkaukseen.

## Komennot

Skripteille ilman päätettä. Vault tulee valinnasta `--vault`, muuttujasta `$DCNOTES_VAULT` tai nykyisestä kansiosta ylöspäin.

```bash
dcnotes search "kysely"            # polku:rivi: teksti
dcnotes --json tags                # koneluettavana
dcnotes backlinks Muistio
dcnotes orphans
dcnotes broken
dcnotes new "Kansio/Uusi nimi"
dcnotes daily
dcnotes rename Vanha "Kansio/Uusi"  # päivittää linkit
dcnotes graph --dot | dot -Tsvg > graafi.svg
dcnotes check                      # exit-koodi 1, jos linkkejä on rikki tai nimiä kahdesti
```

Samanniminen tiedosto voittaa komennon, joten `./tags` avaa aina tiedoston.

## Asetukset

Tiedosto `~/.config/dcnotes/config`, rivit muotoa `avain = arvo`:

| Avain | Merkitys | Oletus |
| --- | --- | --- |
| `theme` | `default`, `nord`, `gruvbox`, `dracula`, `solarized`, `mono`, `light` | `default` |
| `text-width` | Tekstin enimmäisleveys | `100` |
| `tab-width` | Sarkaimen leveys | `4` |
| `preview` | `off` aloittaa lähdetekstistä | päällä |
| `mouse` | `off` jättää hiiren päätteelle | päällä |
| `file-panel` | `off` piilottaa muistiinpanolistan | päällä |
| `left-width`, `right-width` | Sivuruutujen leveydet | `28`, `34` |
| `vault` | Oletusvault | – |
| `clipboard` | `auto`, `osc52`, `tmux`, `screen`, `command`, `file` | `auto` |
| `copy-command` | Kopiointikomento tilaan `command` | – |
| `clip-max` | Tätä suuremmat kopiot (tavua) menevät tiedostoon | `1048576` |
| `daily-folder` | Päivän muistiinpanojen kansio | vaultin juuri |
| `daily-format` | Nimi strftime-muodossa | `%Y-%m-%d` |
| `daily-template` | Malli päivän muistiinpanolle, polku vaultissa | – |
| `templates-folder` | Mallien kansio | `Templates` |

Mallit voivat käyttää muuttujia `{{title}}`, `{{date}}`, `{{time}}` ja `{{date:YYYY-MM-DD}}`.

Tiedostossa `<vault>/.dcnotes/config` voi olla vain neljä viimeistä avainta. Vault voi olla peräisin muualta, joten sen asetukset eivät pääse esimerkiksi ajamaan komentoja.

## Yhteensopivuus Obsidianin kanssa

dcnotes muuttaa tiedostosta vain ne tavut, joita muokkaat, eikä lue tai kirjoita `.obsidian`-kansiota.

Linkkien selvitys, tagit ja nimeämisen tulos on verrattu oikeaan Obsidianiin testivaultissa (`tests/compat`), ja eroja oli 0. Sääntö on päätelty Obsidianin toiminnasta, koska sitä ei ole dokumentoitu, joten se voi muuttua uusissa versioissa. Saman pituisissa kaksoisnimissä Obsidianin oma valinta vaihtelee ajosta toiseen, ja dcnotes valitsee aakkosjärjestyksessä.

Mukana eivät ole liitännäiset, Canvas, Sync, Publish, kuvien näyttäminen eikä graafinen graafinäkymä. Kuva näkyy paikkamerkkinä, ja sen voi avata ulkoisesti vahvistuksen jälkeen.

## Tiedon turvallisuus

- Tallennus on atominen: muistiinpano on aina kokonaan vanha tai kokonaan uusi.
- Jos tiedosto muuttuu levyllä kesken muokkauksen, ohjelma ei kirjoita sen päälle vaan kysyy: lataa levyltä, pidä omani, tallenna kopiona tai näytä erot.
- Istunnon ensimmäisestä tallennuksesta jää varmuuskopio kansioon `~/.local/state/dcnotes/backup`. Kopiot siivotaan 7 päivän jälkeen.
- Roskakoriin siirto vie tiedoston vaultin `.trash`-kansioon, josta sen voi siirtää käsin takaisin.
- Muistiinpanon sisältö tai tiedostonimi ei voi ohjata päätettä eikä ajaa mitään. Linkit ulos avataan vain vahvistuksen jälkeen.

## Rajoitukset

- Usean tiedoston nimeäminen ei ole atominen. Jos se keskeytyy, tiedostot ovat ehjiä, mutta osa linkeistä voi jäädä rikki. Ne näkyvät rikkinäisten linkkien listassa.
- Setext-otsikoita (`Otsikko` ja `===` seuraavalla rivillä) ei tunnisteta, eivätkä rivin sisäiset muotoilut jatku seuraavalle riville.
- Symlinkkejä ei seurata vaultin sisällä.
- Rivittyvillä listakohdilla ei ole riippuvaa sisennystä.
- Yli 32 MiB:n tiedostot avautuvat vain luku -tilassa.
- Sumea haku ei rinnasta `a`:ta ja `ä`:tä.

Ohjelmaa on testattu WSL2:ssa. Oikeaa sähkökatkoa, kylmää levyä ja hitaita verkkolevyjä ei ole testattu.

## Kehitys

```bash
make debug    # ASan ja UBSan
make test     # yksikkötestit, kaaostestit ja ajot pseudopäätteessä
make fuzz     # fuzzerit
make bench    # mittaukset
```

Suunnitteluratkaisut ja mitatut luvut ovat tiedostossa [DESIGN.md](DESIGN.md).
