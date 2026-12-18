#pragma once
#include <drogon/drogon.h>
#include <json/json.h>
#include <string>
#include <algorithm>
#include <vector>

/**
 * Outils
 * Fonctions communes aux contrôleurs : réponses d'erreur, lecture du JSON reçu,
 * notifications et journal d'audit.
 */
namespace Outils
{
    using namespace drogon;

    // Réponse d'erreur : { "message": "..." }
    inline HttpResponsePtr erreur(HttpStatusCode code, const std::string &message)
    {
        Json::Value corps;
        corps["message"] = message;
        auto resp = HttpResponse::newHttpJsonResponse(corps);
        resp->setStatusCode(code);
        return resp;
    }

    // Erreur de validation : { message, errors: { champ: "..." } } (code 422)
    inline HttpResponsePtr erreurValidation(const Json::Value &erreurs)
    {
        Json::Value corps;
        corps["message"] = "Veuillez corriger les champs en erreur.";
        corps["errors"] = erreurs;
        auto resp = HttpResponse::newHttpJsonResponse(corps);
        resp->setStatusCode(k422UnprocessableEntity);
        return resp;
    }

    // Erreur de base de données : on logue la cause et on répond 500
    inline void erreurServeur(const std::function<void(const HttpResponsePtr &)> &callback,
                              const orm::DrogonDbException &e)
    {
        LOG_ERROR << e.base().what();
        callback(erreur(k500InternalServerError, "Erreur serveur."));
    }

    // Identifiant de l'utilisateur connecté (le filtre AuthFilter garantit qu'il existe)
    inline uint64_t idUtilisateur(const HttpRequestPtr &req)
    {
        return req->session()->get<uint64_t>("user_id");
    }

    // Lit un texte du JSON reçu, sans espaces au début ni à la fin ("" si absent)
    inline std::string texte(const Json::Value &json, const char *cle)
    {
        const Json::Value &v = json[cle];
        if (!v.isString())
            return "";
        std::string s = v.asString();
        auto debut = s.find_first_not_of(" \t\r\n");
        if (debut == std::string::npos)
            return "";
        auto fin = s.find_last_not_of(" \t\r\n");
        return s.substr(debut, fin - debut + 1);
    }

    // Lit un identifiant du JSON reçu (0 si absent, null ou invalide)
    inline uint64_t entier(const Json::Value &json, const char *cle)
    {
        const Json::Value &v = json[cle];
        return v.isUInt64() ? v.asUInt64() : 0;
    }

    inline std::string enJson(const Json::Value &v)
    {
        Json::StreamWriterBuilder b;
        b["indentation"] = "";
        return Json::writeString(b, v);
    }

    // Notification pour un utilisateur
    // Notification de l'espace CLIENT d'un utilisateur (entreprise_id vide)
    inline void notifier(uint64_t utilisateurId,
                         const std::string &titre,
                         const std::string &message,
                         const std::string &type,
                         const std::string &lien = "")
    {
        app().getDbClient()->execSqlAsync(
            "INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien) "
            "VALUES (?, NULL, ?, ?, ?, NULLIF(?, ''))",
            [](const orm::Result &) {},
            [](const orm::DrogonDbException &e)
            { LOG_ERROR << "Notification : " << e.base().what(); },
            utilisateurId, titre, message, type, lien);
    }

    // Notification de l'espace d'une ENTREPRISE (visible seulement quand l'utilisateur est dans cet espace)
    inline void notifierEntreprise(uint64_t utilisateurId,
                                   uint64_t entrepriseId,
                                   const std::string &titre,
                                   const std::string &message,
                                   const std::string &type,
                                   const std::string &lien = "")
    {
        app().getDbClient()->execSqlAsync(
            "INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien) "
            "VALUES (?, ?, ?, ?, ?, NULLIF(?, ''))",
            [](const orm::Result &) {},
            [](const orm::DrogonDbException &e)
            { LOG_ERROR << "Notification entreprise : " << e.base().what(); },
            utilisateurId, entrepriseId, titre, message, type, lien);
    }

    // Notification pour l'équipe SAV d'une entreprise (admins et agents actifs), dans l'espace entreprise
    inline void notifierEquipe(uint64_t entrepriseId,
                               uint64_t exclureUtilisateurId,
                               const std::string &titre,
                               const std::string &message,
                               const std::string &type,
                               const std::string &lien = "")
    {
        app().getDbClient()->execSqlAsync(
            "INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien) "
            "SELECT m.utilisateur_id, ?, ?, ?, ?, NULLIF(?, '') "
            "FROM MEMBRE_ENTREPRISE m "
            "WHERE m.entreprise_id = ? AND m.statut = 'ACTIF' "
            "AND m.role IN ('ADMIN_ENTREPRISE', 'AGENT_SAV') AND m.utilisateur_id <> ?",
            [](const orm::Result &) {},
            [](const orm::DrogonDbException &e)
            { LOG_ERROR << "Notification équipe : " << e.base().what(); },
            entrepriseId, titre, message, type, lien, entrepriseId, exclureUtilisateurId);
    }

    // Notification autour d'un ticket : admins, agents, membre affecté et techniciens ayant une intervention dessus
    inline void notifierAutourDuTicket(uint64_t entrepriseId,
                                       uint64_t ticketId,
                                       uint64_t exclureUtilisateurId,
                                       const std::string &titre,
                                       const std::string &message,
                                       const std::string &type,
                                       const std::string &lien = "")
    {
        app().getDbClient()->execSqlAsync(
            "INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien) "
            "SELECT DISTINCT m.utilisateur_id, ?, ?, ?, ?, NULLIF(?, '') "
            "FROM MEMBRE_ENTREPRISE m "
            "WHERE m.entreprise_id = ? AND m.statut = 'ACTIF' AND m.utilisateur_id <> ? "
            "AND (m.role IN ('ADMIN_ENTREPRISE', 'AGENT_SAV') "
            "     OR m.id IN (SELECT t.membre_assigne_id FROM TICKET t WHERE t.id = ?) "
            "     OR m.id IN (SELECT i.technicien_id FROM INTERVENTION i WHERE i.ticket_id = ?))",
            [](const orm::Result &) {},
            [](const orm::DrogonDbException &e)
            { LOG_ERROR << "Notification ticket : " << e.base().what(); },
            entrepriseId, titre, message, type, lien, entrepriseId, exclureUtilisateurId, ticketId, ticketId);
    }
    // Journal d'audit (entrepriseId = 0 si l'action n'est liée à aucune entreprise)
    inline void audit(const HttpRequestPtr &req,
                      uint64_t utilisateurId,
                      uint64_t entrepriseId,
                      const std::string &action,
                      const std::string &entite,
                      uint64_t entiteId,
                      const Json::Value &valeur)
    {
        app().getDbClient()->execSqlAsync(
            "INSERT INTO AUDIT_LOG (utilisateur_id, entreprise_id, action, entite, entite_id, "
            "nouvelle_valeur, adresse_ip) "
            "VALUES (NULLIF(?, 0), NULLIF(?, 0), ?, ?, ?, ?, ?)",
            [](const orm::Result &) {},
            [](const orm::DrogonDbException &e)
            { LOG_ERROR << "Audit : " << e.base().what(); },
            utilisateurId, entrepriseId, action, entite, entiteId, enJson(valeur), req->peerAddr().toIp());
    }

    // Membre actif de l'entreprise pour l'utilisateur connecté
    struct Membre
    {
        uint64_t id;      // MEMBRE_ENTREPRISE.id
        std::string role; // ADMIN_ENTREPRISE, AGENT_SAV ou TECHNICIEN
    };

    // Vérifie que l'utilisateur connecté est membre actif de l'entreprise, avec un des rôles
    // autorisés (n'importe lequel si la liste est vide), puis appelle suite(membre).
    // Sinon, répond 403 : c'est ce qui isole les données des entreprises entre elles.
    inline void avecMembre(const HttpRequestPtr &req,
                           uint64_t entrepriseId,
                           const std::vector<std::string> &rolesAutorises,
                           const std::function<void(const HttpResponsePtr &)> &callback,
                           const std::function<void(const Membre &)> &suite)
    {
        app().getDbClient()->execSqlAsync(
            "SELECT m.id, m.role FROM MEMBRE_ENTREPRISE m "
            "JOIN ENTREPRISE e ON e.id = m.entreprise_id "
            "WHERE m.entreprise_id = ? AND m.utilisateur_id = ? AND m.statut = 'ACTIF' AND e.statut = 'ACTIF'",
            [callback, suite, rolesAutorises](const orm::Result &r)
            {
                if (r.empty())
                {
                    callback(erreur(k403Forbidden, "Accès refusé à cette entreprise."));
                    return;
                }
                Membre membre{r[0]["id"].as<uint64_t>(), r[0]["role"].as<std::string>()};
                if (!rolesAutorises.empty() &&
                    std::find(rolesAutorises.begin(), rolesAutorises.end(), membre.role) == rolesAutorises.end())
                {
                    callback(erreur(k403Forbidden, "Votre rôle ne permet pas cette action."));
                    return;
                }
                suite(membre);
            },
            [callback](const orm::DrogonDbException &e)
            { erreurServeur(callback, e); },
            entrepriseId, idUtilisateur(req));
    }
    // Rattache à un nouveau compte les achats enregistrés avant son inscription (même adresse e-mail)
    inline void rattacherAchats(uint64_t utilisateurId, const std::string &email)
    {
        auto db = app().getDbClient();
        auto erreurBd = [](const orm::DrogonDbException &e)
        { LOG_ERROR << "Rattachement des achats : " << e.base().what(); };

        // 1) Audit des ventes qui vont être rattachées (avant de les modifier)
        db->execSqlAsync(
            "INSERT INTO AUDIT_LOG (utilisateur_id, entreprise_id, action, entite, entite_id) "
            "SELECT ?, a.entreprise_id, 'ACQUISITION_RATTACHEE', 'ACQUISITION', a.id "
            "FROM ACQUISITION a WHERE a.utilisateur_id IS NULL AND LOWER(a.client_email) = LOWER(?)",
            [=](const orm::Result &)
            {
                // 2) Les ventes
                db->execSqlAsync(
                    "UPDATE ACQUISITION SET utilisateur_id = ? "
                    "WHERE utilisateur_id IS NULL AND LOWER(client_email) = LOWER(?)",
                    [=](const orm::Result &ra)
                    {
                        if (ra.affectedRows() == 0)
                            return;
                        // 3) Les biens de ces ventes
                        db->execSqlAsync(
                            "UPDATE BIEN_CLIENT b "
                            "JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
                            "JOIN ACQUISITION a ON a.id = al.acquisition_id "
                            "SET b.utilisateur_id = ? WHERE b.utilisateur_id IS NULL AND a.utilisateur_id = ?",
                            [=](const orm::Result &rb)
                            {
                                if (rb.affectedRows() == 0)
                                    return;
                                notifier(utilisateurId,
                                         "Vos achats ont été retrouvés",
                                         std::to_string(rb.affectedRows()) +
                                             " bien(s) enregistré(s) à votre adresse e-mail ont été ajoutés à votre espace.",
                                         "BIEN",
                                         "/mes-biens");
                            },
                            erreurBd,
                            utilisateurId, utilisateurId);
                    },
                    erreurBd,
                    utilisateurId, email);
            },
            erreurBd,
            utilisateurId, email);
    }

    // Notification pour l'administrateur général (espace de l'entreprise SAVora)
    inline void notifierAdminGeneral(const std::string &titre,
                                     const std::string &message,
                                     const std::string &type,
                                     const std::string &lien = "")
    {
        app().getDbClient()->execSqlAsync(
            "INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien) "
            "SELECT m.utilisateur_id, m.entreprise_id, ?, ?, ?, NULLIF(?, '') FROM MEMBRE_ENTREPRISE m "
            "WHERE m.role = 'ADMIN_GENERAL' AND m.statut = 'ACTIF'",
            [](const orm::Result &) {},
            [](const orm::DrogonDbException &e)
            { LOG_ERROR << "Notification admin : " << e.base().what(); },
            titre, message, type, lien);
    }
}

// namespace Outils