#pragma once
#include <drogon/drogon.h>
#include <string>

/**
 * MotDePasse
 * Hachage et vérification des mots de passe (identique à AuthController.cc : format "sel$hash").
 */
namespace MotDePasse
{
    using namespace drogon;

    inline std::string calculerHash(const std::string &sel, const std::string &motDePasse)
    {
        std::string h = utils::getSha256(sel + motDePasse);
        for (int i = 0; i < 10000; ++i)
            h = utils::getSha256(h + sel + motDePasse);
        return h;
    }

    inline std::string hasher(const std::string &motDePasse)
    {
        unsigned char octets[16];
        utils::secureRandomBytes(octets, sizeof(octets));
        std::string sel = utils::binaryStringToHex(octets, sizeof(octets));
        return sel + "$" + calculerHash(sel, motDePasse);
    }

    inline bool verifier(const std::string &stocke, const std::string &motDePasse)
    {
        auto position = stocke.find('$');
        if (position == std::string::npos)
            return false;
        std::string sel = stocke.substr(0, position);
        std::string attendu = stocke.substr(position + 1);
        std::string calcule = calculerHash(sel, motDePasse);
        if (attendu.size() != calcule.size())
            return false;
        unsigned char difference = 0;
        for (size_t i = 0; i < attendu.size(); ++i)
            difference |= attendu[i] ^ calcule[i];
        return difference == 0;
    }

    // Règles : 8 caractères minimum, une majuscule, un chiffre
    inline bool valide(const std::string &mdp)
    {
        bool majuscule = false, chiffre = false;
        for (char c : mdp)
        {
            if (c >= 'A' && c <= 'Z')
                majuscule = true;
            if (c >= '0' && c <= '9')
                chiffre = true;
        }
        return mdp.size() >= 8 && majuscule && chiffre;
    }
} // namespace MotDePasse