# Rayman 3 macOS Builder

[English](README.md) · **Français**

Transformez votre propre copie GOG de *Rayman 3: Hoodlum Havoc* en une vraie app Mac : sans Windows, sans émulateur, sans rien d’autre à acheter.

![La fenêtre du programme](docs/builder-fr.png)

> **Non officiel, et en bêta.** Ce projet n’a aucun lien avec Ubisoft ni avec GOG.
> **Le jeu n’est pas inclus**, et rien ici n’en contient la moindre partie. Il vous faut votre propre copie, [vendue sur GOG](https://www.gog.com/fr/game/rayman_3_hoodlum_havoc).

## Ce que vous obtenez
- Une app native pour les Mac avec puce Apple, et aussi pour les Mac Intel si vous le souhaitez
- Une image nette, à la résolution de votre écran, en grand écran ou au format d’origine
- Les manettes de jeu, à régler dans l’app
- 10 trophées créés pour cette version
- Vos sauvegardes sur plusieurs Mac, avec votre propre Dropbox (facultatif)

## Ce qu’il vous faut
- macOS 11 ou plus récent
- Environ 5 Go d’espace libre pendant la création
- Le **programme d’installation hors ligne** de GOG : sur gog.com, ouvrez votre bibliothèque, choisissez Rayman 3 et téléchargez l’installateur Windows. Un dossier du jeu déjà installé convient aussi.
- Les outils gratuits d’Apple pour développeurs. S’ils manquent, le programme vous le dit. Pour les installer, ouvrez Terminal et lancez :

  ```bash
  xcode-select --install
  ```

## Créer votre app
1. Téléchargez ce projet (bouton vert **Code**, puis **Download ZIP**) et ouvrez le ZIP.
2. Ouvrez **Terminal**, tapez `zsh` et une espace, glissez le fichier `start.sh` dans la fenêtre, puis appuyez sur Retour.
3. Dans la fenêtre qui s’ouvre, déposez le programme d’installation GOG ou cliquez sur **Choisir…**.
4. Par défaut, l’app est faite pour le type de puce de votre Mac. Cochez la case si elle doit aussi fonctionner sur l’autre type.
5. Cliquez sur **Créer l’app**, et prenez un café. Comptez environ 2 minutes sur un M4 et 7 sur un petit MacBook de 2017.

**Rayman 3** se trouve ensuite dans votre dossier Applications. Tout se passe sur votre Mac : le programme n’envoie rien et ne télécharge rien.
Quand l’app vous convient, **Vider le dossier de travail** libère l’espace.

**Pour mettre à jour**, téléchargez la nouvelle version et recommencez. Vos sauvegardes restent en place.

## Bon à savoir
- Les sauvegardes et les réglages sont dans `~/Library/Application Support/Rayman 3`. Certaines apps de nettoyage suppriment ce dossier avec l’app : gardez-en une copie.
- Pour reprendre des sauvegardes de la version Windows, choisissez **Importer des sauvegardes…** dans le menu Rayman 3.
- Merci de ne pas partager l’app que vous créez : elle contient le jeu.

## Nouveautés (28 décembre 2026)
- Sur les Mac Intel plus anciens, le jeu ne s’arrête plus à la fin d’un des niveaux de la tour. Si c’était le cas chez vous, pensez à mettre à jour.
- « Game over » assombrit maintenant toute la largeur de l’image en écran large
- Un menu pour les boutons de la manette : automatique, Nintendo ou Xbox. Il décide quel bouton valide et lequel revient en arrière dans les menus du jeu.

Avant, le 23 décembre : plus de lignes de couleur au bord des bandes noires ni des menus, des sauvegardes importées qui gardent les deux
copies, des menus et des trophées en portugais du Brésil, et les mêmes éléments communs que notre [builder de Pharaoh](https://github.com/reneezmp/Pharaoh-macOS-Builder).

## Ce qui a été testé

| Mac | macOS | Résultat |
|---|---|---|
| MacBook Air, M4 | 27 | fonctionne |
| MacBook 12 pouces, 2017, Intel Core m3 | 14 (avec OpenCore Legacy Patcher) | fonctionne |

La nouvelle version a été jouée sur les deux.

macOS 11, 12 et 13 devraient convenir, mais personne ne les a encore essayés. Personne n’a encore joué à cette version du début à la fin non plus.
Si vous faites l’un ou l’autre, dites-le dans une « issue », même si tout s’est bien passé.

## En cas de problème
Ouvrez une « issue » (en français ou en anglais) avec le modèle de votre Mac, votre version de macOS, ce que vous faisiez, et le bon fichier :
- la création s’est arrêtée : `~/Library/Logs/r3-builder.log`
- le jeu s’est arrêté : `~/Library/Logs/Rayman 3.log`

Dans le Finder, choisissez **Aller › Aller au dossier…** et collez le chemin. **Ne joignez jamais les fichiers du jeu, le programme d’installation ni l’app.**

## Comment ça marche
Le programme lit la version Windows du jeu sur votre Mac, traduit son code machine en C, puis le compile avec le compilateur d’Apple.
Tout ce que le jeu attend de Windows (image, son, manettes, fichiers) a été réécrit pour macOS.
Pour en savoir plus : [How it works](docs/HOW-IT-WORKS.md) (en anglais).

Ce projet a été réalisé par une seule personne, fan du jeu, avec beaucoup d’aide de modèles d’IA, qui ont écrit le code.

## Licence
Le code de ce projet est sous [licence MIT](LICENSE) : utilisez-le, modifiez-le, partagez-le.
Cette licence ne couvre pas le jeu. *Rayman* et *Rayman 3: Hoodlum Havoc* appartiennent à Ubisoft.
