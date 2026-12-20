#pragma once
#include <drogon/drogon.h>
#include <filesystem>
#include <fstream>
#include <string>

/**
 * Fichiers
 * Envoi d'images (photo de profil, logo) : contrôle du contenu, nom généré, taille limitée à 2 Mo.
 */
namespace Fichiers
{
    using namespace drogon;

    inline std::string racine()
    {
        std::string r = app().getDocumentRoot();
        return r.empty() ? "./public" : r;
    }

    // Supprime une image envoyée auparavant (chemin public "/uploads/...") ; sans effet si le chemin est inattendu
    inline void supprimer(const std::string &cheminPublic)
    {
        if (cheminPublic.rfind("/uploads/", 0) != 0 || cheminPublic.find("..") != std::string::npos)
            return;
        std::error_code ec;
        std::filesystem::remove(racine() + cheminPublic, ec);
    }

    // Enregistre l'image du formulaire (champ multipart) dans public/uploads/<dossier>/
    // Retourne true et le chemin public, ou false et un message d'erreur.
    inline bool enregistrerImage(const HttpRequestPtr &req, const std::string &dossier, std::string &cheminPublic, std::string &message)
    {
        MultiPartParser envoi;
        if (envoi.parse(req) != 0 || envoi.getFiles().size() != 1)
        {
            message = "Envoyez un seul fichier image.";
            return false;
        }

        const auto &fichier = envoi.getFiles()[0];
        if (fichier.fileLength() == 0 || fichier.fileLength() > 2 * 1024 * 1024)
        {
            message = "L'image doit peser 2 Mo au maximum.";
            return false;
        }

        std::string contenu(fichier.fileData(), fichier.fileLength());

        // Le type réel se lit dans les premiers octets, pas dans le nom du fichier
        std::string extension;
        if (contenu.size() >= 3 && static_cast<unsigned char>(contenu[0]) == 0xFF &&
            static_cast<unsigned char>(contenu[1]) == 0xD8 && static_cast<unsigned char>(contenu[2]) == 0xFF)
            extension = "jpg";
        else if (contenu.size() >= 8 && contenu.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0)
            extension = "png";
        else if (contenu.size() >= 12 && contenu.compare(0, 4, "RIFF") == 0 && contenu.compare(8, 4, "WEBP") == 0)
            extension = "webp";
        else
        {
            message = "Format non reconnu : utilisez une image JPG, PNG ou WebP.";
            return false;
        }

        std::string repertoire = racine() + "/uploads/" + dossier;
        std::error_code ec;
        std::filesystem::create_directories(repertoire, ec);

        std::string nom = utils::getUuid() + "." + extension;
        std::ofstream sortie(repertoire + "/" + nom, std::ios::binary);
        if (!sortie)
        {
            message = "Impossible d'enregistrer l'image.";
            return false;
        }
        sortie.write(contenu.data(), static_cast<std::streamsize>(contenu.size()));
        sortie.close();

        cheminPublic = "/uploads/" + dossier + "/" + nom;
        return true;
    }
} // namespace Fichiers