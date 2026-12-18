#include "EntrepriseTicketController.h"
#include "../utils/Outils.h"
#include <algorithm>
#include <vector>

using namespace drogon;
using namespace Outils;

// ------------------------------------------------------------
// Utilitaires propres à ce fichier
// ------------------------------------------------------------

static const std::vector<std::string> ROLES_SAV = {"ADMIN_ENTREPRISE", "AGENT_SAV"};
static const std::vector<std::string> TOUS_LES_ROLES = {};

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Changements de statut autorisés pour l'équipe (la clôture reste réservée au client)
static bool transitionPermise(const std::string &de, const std::string &vers)
{
    if (de == "OUVERT")
        return vers == "EN_COURS";
    if (de == "EN_COURS")
        return vers == "EN_ATTENTE_CLIENT" || vers == "RESOLU";
    if (de == "EN_ATTENTE_CLIENT")
        return vers == "EN_COURS" || vers == "RESOLU";
    if (de == "RESOLU")
        return vers == "EN_COURS"; // réouverture
    return false;
}

// Admin et agent SAV agissent sur tous les tickets ; un technicien seulement sur les siens
static bool peutAgir(const Membre &m, uint64_t assigneId)
{
    if (m.role == "ADMIN_ENTREPRISE" || m.role == "AGENT_SAV")
        return true;
    return m.role == "TECHNICIEN" && assigneId == m.id;
}

// Charge le ticket de l'entreprise (404 sinon) puis appelle suite(ligne).
// La ligne n'est valable que pendant l'appel : lire les valeurs tout de suite.
static void chargerTicket(uint64_t entrepriseId,
                          uint64_t ticketId,
                          const std::function<void(const HttpResponsePtr &)> &callback,
                          const std::function<void(const orm::Row &)> &suite)
{
    app().getDbClient()->execSqlAsync(
        "SELECT id, reference, titre, statut, priorite, utilisateur_id, membre_assigne_id "
        "FROM TICKET WHERE id = ? AND entreprise_id = ?",
        [callback, suite](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Ticket introuvable."));
                return;
            }
            suite(r[0]);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        ticketId, entrepriseId);
}

// Message envoyé au client quand l'équipe change le statut
struct MessageClient
{
    std::string titre;
    std::string message;
    std::string type;
};

static MessageClient messagePourClient(const std::string &reference, const std::string &statut)
{
    if (statut == "RESOLU")
        return {"Ticket " + reference + " résolu",
                "Votre problème est indiqué comme résolu. Merci de confirmer la résolution.",
                "TICKET_RESOLU"};
    if (statut == "EN_ATTENTE_CLIENT")
        return {"Ticket " + reference + " : votre réponse est attendue",
                "L'entreprise a besoin d'informations de votre part. Ouvrez le ticket pour répondre.",
                "TICKET"};
    return {"Ticket " + reference + " en cours", "Votre réclamation est en cours de traitement.", "TICKET"};
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/membres
// Membres actifs (pour choisir à qui affecter un ticket)
// ------------------------------------------------------------
void EntrepriseTicketController::membres(const HttpRequestPtr &req,
                                         std::function<void(const HttpResponsePtr &)> &&callback,
                                         uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, ROLES_SAV, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "SELECT m.id, m.role, u.nom FROM MEMBRE_ENTREPRISE m "
                     "JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
                     "WHERE m.entreprise_id = ? AND m.statut = 'ACTIF' ORDER BY u.nom",
                     [callback](const orm::Result &r)
                     {
                         Json::Value liste(Json::arrayValue);
                         for (const auto &l : r)
                         {
                             Json::Value m;
                             m["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                             m["nom"] = l["nom"].as<std::string>();
                             m["role"] = l["role"].as<std::string>();
                             liste.append(m);
                         }
                         Json::Value corps;
                         corps["membres"] = liste;
                         callback(HttpResponse::newHttpJsonResponse(corps));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     entrepriseId); });
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/tickets
// Admin et agent : tous les tickets ; technicien : seulement les siens
// ------------------------------------------------------------
void EntrepriseTicketController::liste(const HttpRequestPtr &req,
                                       std::function<void(const HttpResponsePtr &)> &&callback,
                                       uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &m)
               { app().getDbClient()->execSqlAsync(
                     "SELECT t.id, t.reference, t.categorie, t.titre, t.statut, t.priorite, t.created_at, "
                     "       t.membre_assigne_id, c.nom AS client_nom, al.nom_produit AS bien_nom, a.nom AS agent_nom "
                     "FROM TICKET t "
                     "JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
                     "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
                     "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
                     "LEFT JOIN MEMBRE_ENTREPRISE mm ON mm.id = t.membre_assigne_id "
                     "LEFT JOIN UTILISATEUR a ON a.id = mm.utilisateur_id "
                     "WHERE t.entreprise_id = ? AND (? <> 'TECHNICIEN' OR t.membre_assigne_id = ? "
                     "  OR EXISTS (SELECT 1 FROM INTERVENTION i WHERE i.ticket_id = t.id AND i.technicien_id = ?)) "
                     "ORDER BY t.created_at DESC, t.id DESC LIMIT 300",
                     [callback](const orm::Result &r)
                     {
                         Json::Value liste(Json::arrayValue);
                         for (const auto &l : r)
                         {
                             Json::Value t;
                             t["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                             t["reference"] = l["reference"].as<std::string>();
                             t["categorie"] = l["categorie"].as<std::string>();
                             t["titre"] = l["titre"].as<std::string>();
                             t["statut"] = l["statut"].as<std::string>();
                             t["priorite"] = l["priorite"].as<std::string>();
                             t["created_at"] = l["created_at"].as<std::string>();
                             t["client_nom"] = l["client_nom"].as<std::string>();
                             t["bien_nom"] = texteOuNull(l, "bien_nom");
                             t["agent_nom"] = texteOuNull(l, "agent_nom");
                             liste.append(t);
                         }
                         Json::Value corps;
                         corps["tickets"] = liste;
                         callback(HttpResponse::newHttpJsonResponse(corps));
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     entrepriseId, m.role, m.id, m.id); });
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/tickets/{ticketId}
// Ticket complet : client, garantie, historique, commentaires (publics et internes), interventions
// ------------------------------------------------------------
void EntrepriseTicketController::detail(const HttpRequestPtr &req,
                                        std::function<void(const HttpResponsePtr &)> &&callback,
                                        uint64_t entrepriseId,
                                        uint64_t ticketId)
{
    uint64_t uid = idUtilisateur(req);

    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &m)
               {
        auto db = app().getDbClient();
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };
        auto corps = std::make_shared<Json::Value>();

        // 1) Le ticket
        db->execSqlAsync(
            "SELECT t.id, t.reference, t.categorie, t.titre, t.description, t.statut, t.priorite, "
            "       t.created_at, t.date_resolution, t.date_cloture, t.membre_assigne_id, "
            "       c.nom AS client_nom, c.email AS client_email, c.telephone AS client_telephone, "
            "       al.nom_produit AS bien_nom, "
            "       g.type AS garantie_type, g.date_debut AS garantie_debut, g.date_fin AS garantie_fin, "
            "       g.couverture AS garantie_couverture, g.exclusions AS garantie_exclusions, "
            "       (g.id IS NOT NULL AND DATE(t.created_at) BETWEEN g.date_debut AND g.date_fin) AS garantie_valide, "
            "       a.nom AS agent_nom "
            "FROM TICKET t "
            "JOIN UTILISATEUR c ON c.id = t.utilisateur_id "
            "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
            "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
            "LEFT JOIN GARANTIE g ON g.id = t.garantie_id "
            "LEFT JOIN MEMBRE_ENTREPRISE mm ON mm.id = t.membre_assigne_id "
            "LEFT JOIN UTILISATEUR a ON a.id = mm.utilisateur_id "
                        "WHERE t.id = ? AND t.entreprise_id = ? AND (? <> 'TECHNICIEN' OR t.membre_assigne_id = ? "
            "  OR EXISTS (SELECT 1 FROM INTERVENTION i WHERE i.ticket_id = t.id AND i.technicien_id = ?))",
            
            [=](const orm::Result &r) {
                if (r.empty())
                {
                    callback(erreur(k404NotFound, "Ticket introuvable."));
                    return;
                }

                const auto &l = r[0];
                Json::Value t;
                t["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                t["reference"] = l["reference"].as<std::string>();
                t["categorie"] = l["categorie"].as<std::string>();
                t["titre"] = l["titre"].as<std::string>();
                t["description"] = l["description"].as<std::string>();
                t["statut"] = l["statut"].as<std::string>();
                t["priorite"] = l["priorite"].as<std::string>();
                t["created_at"] = l["created_at"].as<std::string>();
                t["date_resolution"] = texteOuNull(l, "date_resolution");
                t["date_cloture"] = texteOuNull(l, "date_cloture");
                t["membre_assigne_id"] = l["membre_assigne_id"].isNull()
                                             ? Json::Value()
                                             : Json::Value((Json::UInt64)l["membre_assigne_id"].as<uint64_t>());
                t["agent_nom"] = texteOuNull(l, "agent_nom");
                t["client_nom"] = l["client_nom"].as<std::string>();
                t["client_email"] = l["client_email"].as<std::string>();
                t["client_telephone"] = texteOuNull(l, "client_telephone");
                t["bien_nom"] = texteOuNull(l, "bien_nom");
                t["garantie_type"] = texteOuNull(l, "garantie_type");
                t["garantie_debut"] = texteOuNull(l, "garantie_debut");
                t["garantie_fin"] = texteOuNull(l, "garantie_fin");
                t["garantie_couverture"] = texteOuNull(l, "garantie_couverture");
                t["garantie_exclusions"] = texteOuNull(l, "garantie_exclusions");
                t["garantie_valide"] = l["garantie_valide"].as<int>() != 0;
                (*corps)["ticket"] = t;

                // 2) Historique complet
                db->execSqlAsync(
                    "SELECT h.action, h.ancien_statut, h.nouveau_statut, h.commentaire, h.created_at, u.nom "
                    "FROM HISTORIQUE_TICKET h JOIN UTILISATEUR u ON u.id = h.utilisateur_id "
                    "WHERE h.ticket_id = ? ORDER BY h.created_at, h.id",
                    [=](const orm::Result &rh) {
                        Json::Value histo(Json::arrayValue);
                        for (const auto &h : rh)
                        {
                            Json::Value e;
                            e["action"] = h["action"].as<std::string>();
                            e["ancien_statut"] = texteOuNull(h, "ancien_statut");
                            e["nouveau_statut"] = texteOuNull(h, "nouveau_statut");
                            e["commentaire"] = texteOuNull(h, "commentaire");
                            e["created_at"] = h["created_at"].as<std::string>();
                            e["auteur"] = h["nom"].as<std::string>();
                            histo.append(e);
                        }
                        (*corps)["historique"] = histo;

                        // 3) Commentaires publics et notes internes
                        db->execSqlAsync(
                            "SELECT c.id, c.contenu, c.visibilite, c.created_at, u.nom, "
                            "       (c.utilisateur_id = ?) AS est_moi "
                            "FROM TICKET_COMMENTAIRE c JOIN UTILISATEUR u ON u.id = c.utilisateur_id "
                            "WHERE c.ticket_id = ? ORDER BY c.created_at, c.id",
                            [=](const orm::Result &rc) {
                                Json::Value commentaires(Json::arrayValue);
                                for (const auto &c : rc)
                                {
                                    Json::Value e;
                                    e["id"] = (Json::UInt64)c["id"].as<uint64_t>();
                                    e["contenu"] = c["contenu"].as<std::string>();
                                    e["visibilite"] = c["visibilite"].as<std::string>();
                                    e["created_at"] = c["created_at"].as<std::string>();
                                    e["auteur"] = c["nom"].as<std::string>();
                                    e["est_moi"] = c["est_moi"].as<int>() != 0;
                                    commentaires.append(e);
                                }
                                (*corps)["commentaires"] = commentaires;

                                // 4) Interventions
                                db->execSqlAsync(
                                    "SELECT i.id, i.type, i.diagnostic, i.travaux_effectues, i.resultat, "
                                    "       i.date_debut, i.date_fin, i.statut, u.nom AS technicien_nom "
                                    "FROM INTERVENTION i "
                                    "JOIN MEMBRE_ENTREPRISE mm ON mm.id = i.technicien_id "
                                    "JOIN UTILISATEUR u ON u.id = mm.utilisateur_id "
                                    "WHERE i.ticket_id = ? ORDER BY i.created_at, i.id",
                                    [=](const orm::Result &ri) {
                                        Json::Value interventions(Json::arrayValue);
                                        for (const auto &i : ri)
                                        {
                                            Json::Value e;
                                            e["id"] = (Json::UInt64)i["id"].as<uint64_t>();
                                            e["type"] = i["type"].as<std::string>();
                                            e["statut"] = i["statut"].as<std::string>();
                                            e["diagnostic"] = texteOuNull(i, "diagnostic");
                                            e["travaux_effectues"] = texteOuNull(i, "travaux_effectues");
                                            e["resultat"] = texteOuNull(i, "resultat");
                                            e["date_debut"] = texteOuNull(i, "date_debut");
                                            e["date_fin"] = texteOuNull(i, "date_fin");
                                            e["technicien"] = i["technicien_nom"].as<std::string>();
                                            interventions.append(e);
                                        }
                                        (*corps)["interventions"] = interventions;
                                        callback(HttpResponse::newHttpJsonResponse(*corps));
                                    },
                                    erreurBd,
                                    ticketId);
                            },
                            erreurBd,
                            uid, ticketId);
                    },
                    erreurBd,
                    ticketId);
            },
                erreurBd, ticketId, entrepriseId, m.role, m.id, m.id); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/tickets/{ticketId}/affecter
// Corps : { membre_id }  (admin et agent SAV)
// ------------------------------------------------------------
void EntrepriseTicketController::affecter(const HttpRequestPtr &req,
                                          std::function<void(const HttpResponsePtr &)> &&callback,
                                          uint64_t entrepriseId,
                                          uint64_t ticketId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    uint64_t membreCibleId = entier(*json, "membre_id");
    if (membreCibleId == 0)
    {
        Json::Value e(Json::objectValue);
        e["membre_id"] = "Choisissez un membre.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_SAV, callback, [=](const Membre &)
               { chargerTicket(entrepriseId, ticketId, callback, [=](const orm::Row &t)
                               {
            std::string statut = t["statut"].as<std::string>();
            std::string reference = t["reference"].as<std::string>();
            uint64_t clientId = t["utilisateur_id"].as<uint64_t>();
            uint64_t assigneActuel = t["membre_assigne_id"].isNull() ? 0 : t["membre_assigne_id"].as<uint64_t>();

            if (statut == "CLOTURE")
            {
                callback(erreur(k409Conflict, "Ce ticket est clôturé : affectation impossible."));
                return;
            }
            if (assigneActuel == membreCibleId)
            {
                Json::Value corps;
                corps["message"] = "Ce membre est déjà en charge du ticket.";
                callback(HttpResponse::newHttpJsonResponse(corps));
                return;
            }

            // Le membre cible doit appartenir à la même entreprise et être actif
            app().getDbClient()->execSqlAsync(
                "SELECT m.utilisateur_id, u.nom FROM MEMBRE_ENTREPRISE m "
                "JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
                "WHERE m.id = ? AND m.entreprise_id = ? AND m.statut = 'ACTIF'",
                [=](const orm::Result &rm) {
                    if (rm.empty())
                    {
                        Json::Value e(Json::objectValue);
                        e["membre_id"] = "Ce membre n'appartient pas à votre entreprise.";
                        callback(erreurValidation(e));
                        return;
                    }
                    uint64_t cibleUserId = rm[0]["utilisateur_id"].as<uint64_t>();
                    std::string cibleNom = rm[0]["nom"].as<std::string>();

                    // La première affectation fait passer le ticket de OUVERT à EN_COURS
                    std::string nouveauStatut = (statut == "OUVERT") ? "EN_COURS" : statut;

                    app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                        if (!trans)
                        {
                            callback(erreur(k500InternalServerError, "Erreur serveur."));
                            return;
                        }
                        auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                            trans->rollback();
                            erreurServeur(callback, e);
                        };

                        trans->execSqlAsync(
                            "UPDATE TICKET SET membre_assigne_id = ?, statut = ? "
                            "WHERE id = ? AND entreprise_id = ? AND statut = ?",
                            [=](const orm::Result &res) {
                                if (res.affectedRows() == 0)
                                {
                                    trans->rollback();
                                    callback(erreur(k409Conflict, "Le ticket a changé entre-temps : rechargez la page."));
                                    return;
                                }

                                trans->execSqlAsync(
                                    "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                                    "ancien_statut, nouveau_statut, commentaire) "
                                    "VALUES (?, ?, 'AFFECTATION', ?, ?, ?)",
                                    [=](const orm::Result &) {
                                        Json::Value valeur;
                                        valeur["reference"] = reference;
                                        valeur["membre_id"] = (Json::UInt64)membreCibleId;
                                        valeur["membre_nom"] = cibleNom;
                                        valeur["ancien_statut"] = statut;
                                        valeur["nouveau_statut"] = nouveauStatut;
                                        audit(req, uid, entrepriseId, "TICKET_AFFECTE", "TICKET", ticketId, valeur);

                                        if (cibleUserId != uid)
                                            notifierEntreprise(cibleUserId,
                                                                entrepriseId,
                                                                "Ticket " + reference + " vous est affecté",
                                                                "Un ticket vous a été confié.",
                                                                "TICKET",
                                                                "/entreprise/" + std::to_string(entrepriseId) + "/tickets/" +
                                                                    std::to_string(ticketId));
                                        if (clientId != uid)
                                            notifier(clientId,
                                                     "Ticket " + reference + " pris en charge",
                                                     cibleNom + " s'occupe de votre demande.",
                                                     "TICKET",
                                                     "/mes-tickets/" + std::to_string(ticketId));

                                        Json::Value corps;
                                        corps["message"] = "Ticket affecté à " + cibleNom + ".";
                                        callback(HttpResponse::newHttpJsonResponse(corps));
                                    },
                                    erreurTx,
                                    ticketId, uid, statut, nouveauStatut, "Affecté à " + cibleNom);
                            },
                            erreurTx,
                            membreCibleId, nouveauStatut, ticketId, entrepriseId, statut);
                    });
                },
                [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); },
                membreCibleId, entrepriseId); }); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/tickets/{ticketId}/statut
// Corps : { statut, note? }  (statut : EN_COURS, EN_ATTENTE_CLIENT ou RESOLU)
// ------------------------------------------------------------
void EntrepriseTicketController::changerStatut(const HttpRequestPtr &req,
                                               std::function<void(const HttpResponsePtr &)> &&callback,
                                               uint64_t entrepriseId,
                                               uint64_t ticketId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nouveau = texte(*json, "statut");
    std::string note = texte(*json, "note");

    Json::Value erreurs(Json::objectValue);
    if (nouveau != "EN_COURS" && nouveau != "EN_ATTENTE_CLIENT" && nouveau != "RESOLU")
        erreurs["statut"] = "Statut invalide.";
    if (note.size() > 1000)
        erreurs["note"] = "La note est trop longue.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &acteur)
               { chargerTicket(entrepriseId, ticketId, callback, [=](const orm::Row &t)
                               {
            std::string ancien = t["statut"].as<std::string>();
            std::string reference = t["reference"].as<std::string>();
            uint64_t clientId = t["utilisateur_id"].as<uint64_t>();
            uint64_t assigneId = t["membre_assigne_id"].isNull() ? 0 : t["membre_assigne_id"].as<uint64_t>();

            if (!peutAgir(acteur, assigneId))
            {
                callback(erreur(k403Forbidden, "Ce ticket ne vous est pas affecté."));
                return;
            }
            if (!transitionPermise(ancien, nouveau))
            {
                callback(erreur(k409Conflict, "Ce changement de statut n'est pas autorisé."));
                return;
            }

            app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                if (!trans)
                {
                    callback(erreur(k500InternalServerError, "Erreur serveur."));
                    return;
                }
                auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                    trans->rollback();
                    erreurServeur(callback, e);
                };

                // date_resolution d'abord : MySQL évalue les affectations de gauche à droite
                trans->execSqlAsync(
                    "UPDATE TICKET SET date_resolution = CASE WHEN ? = 'RESOLU' THEN NOW() ELSE NULL END, "
                    "statut = ? WHERE id = ? AND entreprise_id = ? AND statut = ?",
                    [=](const orm::Result &res) {
                        if (res.affectedRows() == 0)
                        {
                            trans->rollback();
                            callback(erreur(k409Conflict, "Le ticket a changé entre-temps : rechargez la page."));
                            return;
                        }

                        trans->execSqlAsync(
                            "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                            "ancien_statut, nouveau_statut, commentaire) "
                            "VALUES (?, ?, 'CHANGEMENT_STATUT', ?, ?, NULLIF(?, ''))",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["reference"] = reference;
                                valeur["ancien_statut"] = ancien;
                                valeur["nouveau_statut"] = nouveau;
                                audit(req, uid, entrepriseId, "TICKET_STATUT", "TICKET", ticketId, valeur);

                                if (clientId != uid)
                                {
                                    MessageClient m = messagePourClient(reference, nouveau);
                                    notifier(clientId, m.titre, m.message, m.type,
                                             "/mes-tickets/" + std::to_string(ticketId));
                                }

                                Json::Value corps;
                                corps["message"] = "Statut mis à jour.";
                                callback(HttpResponse::newHttpJsonResponse(corps));
                            },
                            erreurTx,
                            ticketId, uid, ancien, nouveau, note);
                    },
                    erreurTx,
                    nouveau, nouveau, ticketId, entrepriseId, ancien);
            }); }); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/tickets/{ticketId}/priorite
// Corps : { priorite }  (BASSE, NORMALE, HAUTE ou URGENTE ; admin et agent SAV)
// ------------------------------------------------------------
void EntrepriseTicketController::changerPriorite(const HttpRequestPtr &req,
                                                 std::function<void(const HttpResponsePtr &)> &&callback,
                                                 uint64_t entrepriseId,
                                                 uint64_t ticketId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nouvelle = texte(*json, "priorite");
    if (nouvelle != "BASSE" && nouvelle != "NORMALE" && nouvelle != "HAUTE" && nouvelle != "URGENTE")
    {
        Json::Value e(Json::objectValue);
        e["priorite"] = "Priorité invalide.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_SAV, callback, [=](const Membre &)
               { chargerTicket(entrepriseId, ticketId, callback, [=](const orm::Row &t)
                               {
            std::string ancienne = t["priorite"].as<std::string>();
            std::string reference = t["reference"].as<std::string>();

            if (ancienne == nouvelle)
            {
                Json::Value corps;
                corps["message"] = "La priorité est déjà définie.";
                callback(HttpResponse::newHttpJsonResponse(corps));
                return;
            }

            app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                if (!trans)
                {
                    callback(erreur(k500InternalServerError, "Erreur serveur."));
                    return;
                }
                auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                    trans->rollback();
                    erreurServeur(callback, e);
                };

                trans->execSqlAsync(
                    "UPDATE TICKET SET priorite = ? WHERE id = ? AND entreprise_id = ?",
                    [=](const orm::Result &) {
                        trans->execSqlAsync(
                            "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                            "ancien_statut, nouveau_statut, commentaire) "
                            "VALUES (?, ?, 'CHANGEMENT_PRIORITE', NULL, NULL, ?)",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["reference"] = reference;
                                valeur["ancienne_priorite"] = ancienne;
                                valeur["nouvelle_priorite"] = nouvelle;
                                audit(req, uid, entrepriseId, "TICKET_PRIORITE", "TICKET", ticketId, valeur);

                                Json::Value corps;
                                corps["message"] = "Priorité mise à jour.";
                                callback(HttpResponse::newHttpJsonResponse(corps));
                            },
                            erreurTx,
                            ticketId, uid, "Priorité : " + ancienne + " → " + nouvelle);
                    },
                    erreurTx,
                    nouvelle, ticketId, entrepriseId);
            }); }); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/tickets/{ticketId}/commentaires
// Corps : { contenu, visibilite }  (PUBLIQUE : vu par le client ; INTERNE : réservé à l'équipe)
// ------------------------------------------------------------
void EntrepriseTicketController::commenter(const HttpRequestPtr &req,
                                           std::function<void(const HttpResponsePtr &)> &&callback,
                                           uint64_t entrepriseId,
                                           uint64_t ticketId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string contenu = texte(*json, "contenu");
    std::string visibilite = texte(*json, "visibilite");
    if (visibilite.empty())
        visibilite = "PUBLIQUE";

    Json::Value erreurs(Json::objectValue);
    if (contenu.empty())
        erreurs["contenu"] = "Le message est vide.";
    else if (contenu.size() > 2000)
        erreurs["contenu"] = "Le message est trop long.";
    if (visibilite != "PUBLIQUE" && visibilite != "INTERNE")
        erreurs["visibilite"] = "Visibilité invalide.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, TOUS_LES_ROLES, callback, [=](const Membre &acteur)
               { chargerTicket(entrepriseId, ticketId, callback, [=](const orm::Row &t)
                               {
            std::string statut = t["statut"].as<std::string>();
            std::string reference = t["reference"].as<std::string>();
            uint64_t clientId = t["utilisateur_id"].as<uint64_t>();
            uint64_t assigneId = t["membre_assigne_id"].isNull() ? 0 : t["membre_assigne_id"].as<uint64_t>();

            if (!peutAgir(acteur, assigneId))
            {
                callback(erreur(k403Forbidden, "Ce ticket ne vous est pas affecté."));
                return;
            }
            if (visibilite == "PUBLIQUE" && statut == "CLOTURE")
            {
                callback(erreur(k409Conflict, "Ticket clôturé : seules les notes internes sont possibles."));
                return;
            }

            bool interne = (visibilite == "INTERNE");
            std::string action = interne ? "NOTE_INTERNE" : "COMMENTAIRE";
            std::string resume = interne ? "Note interne ajoutée" : "Réponse envoyée au client";

            app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                if (!trans)
                {
                    callback(erreur(k500InternalServerError, "Erreur serveur."));
                    return;
                }
                auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                    trans->rollback();
                    erreurServeur(callback, e);
                };

                trans->execSqlAsync(
                    "INSERT INTO TICKET_COMMENTAIRE (ticket_id, utilisateur_id, contenu, visibilite) "
                    "VALUES (?, ?, ?, ?)",
                    [=](const orm::Result &res) {
                        uint64_t commentaireId = res.insertId();

                        trans->execSqlAsync(
                            "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                            "ancien_statut, nouveau_statut, commentaire) "
                            "VALUES (?, ?, ?, NULL, NULL, ?)",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["reference"] = reference;
                                valeur["commentaire_id"] = (Json::UInt64)commentaireId;
                                valeur["visibilite"] = visibilite;
                                audit(req, uid, entrepriseId, "TICKET_COMMENTE", "TICKET", ticketId, valeur);

                                // Seuls les messages publics préviennent le client
                                if (!interne && clientId != uid)
                                    notifier(clientId,
                                             "Nouveau message sur " + reference,
                                             "L'entreprise a répondu à votre ticket.",
                                             "TICKET",
                                             "/mes-tickets/" + std::to_string(ticketId));

                                Json::Value corps;
                                corps["message"] = interne ? "Note interne ajoutée." : "Message envoyé au client.";
                                corps["id"] = (Json::UInt64)commentaireId;
                                auto resp = HttpResponse::newHttpJsonResponse(corps);
                                resp->setStatusCode(k201Created);
                                callback(resp);
                            },
                            erreurTx,
                            ticketId, uid, action, resume);
                    },
                    erreurTx,
                    ticketId, uid, contenu, visibilite);
            }); }); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/tickets/{ticketId}/cloturer
// Clôture manuelle d'un ticket résolu (admin et agent SAV)
// ------------------------------------------------------------
void EntrepriseTicketController::cloturer(const HttpRequestPtr &req,
                                          std::function<void(const HttpResponsePtr &)> &&callback,
                                          uint64_t entrepriseId,
                                          uint64_t ticketId)
{
    uint64_t uid = idUtilisateur(req);

    avecMembre(req, entrepriseId, ROLES_SAV, callback, [=](const Membre &)
               { chargerTicket(entrepriseId, ticketId, callback, [=](const orm::Row &t)
                               {
            std::string statut = t["statut"].as<std::string>();
            std::string reference = t["reference"].as<std::string>();
            uint64_t clientId = t["utilisateur_id"].as<uint64_t>();

            if (statut != "RESOLU")
            {
                callback(erreur(k409Conflict, "Seul un ticket résolu peut être clôturé."));
                return;
            }

            app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                if (!trans)
                {
                    callback(erreur(k500InternalServerError, "Erreur serveur."));
                    return;
                }
                auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                    trans->rollback();
                    erreurServeur(callback, e);
                };

                trans->execSqlAsync(
                    "UPDATE TICKET SET statut = 'CLOTURE', date_cloture = NOW() "
                    "WHERE id = ? AND entreprise_id = ? AND statut = 'RESOLU'",
                    [=](const orm::Result &res) {
                        if (res.affectedRows() == 0)
                        {
                            trans->rollback();
                            callback(erreur(k409Conflict, "Le ticket a changé entre-temps : rechargez la page."));
                            return;
                        }

                        trans->execSqlAsync(
                            "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                            "ancien_statut, nouveau_statut, commentaire) "
                            "VALUES (?, ?, 'CLOTURE_EQUIPE', 'RESOLU', 'CLOTURE', ?)",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["reference"] = reference;
                                valeur["par"] = "equipe";
                                audit(req, uid, entrepriseId, "TICKET_CLOTURE", "TICKET", ticketId, valeur);

                                if (clientId != uid)
                                    notifier(clientId,
                                             "Ticket " + reference + " clôturé",
                                             "L'entreprise a clôturé votre ticket. Si le problème persiste, ouvrez un nouveau ticket.",
                                             "TICKET_RESOLU",
                                             "/mes-tickets/" + std::to_string(ticketId));
                                notifierAutourDuTicket(entrepriseId,
                                                       ticketId,
                                                       uid,
                                                       "Ticket " + reference + " clôturé",
                                                       "Le ticket a été clôturé par l'équipe.",
                                                       "TICKET_RESOLU",
                                                       "/entreprise/" + std::to_string(entrepriseId) + "/tickets/" +
                                                           std::to_string(ticketId));

                                Json::Value corps;
                                corps["message"] = "Ticket clôturé.";
                                callback(HttpResponse::newHttpJsonResponse(corps));
                            },
                            erreurTx,
                            ticketId, uid, "Clôturé par l'équipe");
                    },
                    erreurTx,
                    ticketId, entrepriseId);
            }); }); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/tickets/{ticketId}/categorie
// Corps : { categorie }  (admin et agent SAV : correction de la qualification)
// ------------------------------------------------------------
static const std::vector<std::string> CATEGORIES_TICKET = {"Panne technique",
                                                           "Défaut de fabrication",
                                                           "Problème de fonctionnement",
                                                           "Demande de réparation",
                                                           "Demande de remplacement",
                                                           "Réclamation commerciale",
                                                           "Demande d'information"};

void EntrepriseTicketController::changerCategorie(const HttpRequestPtr &req,
                                                  std::function<void(const HttpResponsePtr &)> &&callback,
                                                  uint64_t entrepriseId,
                                                  uint64_t ticketId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nouvelle = texte(*json, "categorie");
    if (std::find(CATEGORIES_TICKET.begin(), CATEGORIES_TICKET.end(), nouvelle) == CATEGORIES_TICKET.end())
    {
        Json::Value e(Json::objectValue);
        e["categorie"] = "Catégorie invalide.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_SAV, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "SELECT reference, categorie, statut FROM TICKET WHERE id = ? AND entreprise_id = ?",
                     [=](const orm::Result &r)
                     {
                         if (r.empty())
                         {
                             callback(erreur(k404NotFound, "Ticket introuvable."));
                             return;
                         }
                         std::string reference = r[0]["reference"].as<std::string>();
                         std::string ancienne = r[0]["categorie"].as<std::string>();

                         if (r[0]["statut"].as<std::string>() == "CLOTURE")
                         {
                             callback(erreur(k409Conflict, "Ce ticket est clôturé."));
                             return;
                         }
                         if (ancienne == nouvelle)
                         {
                             Json::Value corps;
                             corps["message"] = "La catégorie est déjà définie.";
                             callback(HttpResponse::newHttpJsonResponse(corps));
                             return;
                         }

                         app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans)
                                                                  {
                    if (!trans)
                    {
                        callback(erreur(k500InternalServerError, "Erreur serveur."));
                        return;
                    }
                    auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                        trans->rollback();
                        erreurServeur(callback, e);
                    };

                    trans->execSqlAsync(
                        "UPDATE TICKET SET categorie = ? WHERE id = ? AND entreprise_id = ?",
                        [=](const orm::Result &) {
                            trans->execSqlAsync(
                                "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                                "ancien_statut, nouveau_statut, commentaire) "
                                "VALUES (?, ?, 'CHANGEMENT_CATEGORIE', NULL, NULL, ?)",
                                [=](const orm::Result &) {
                                    Json::Value valeur;
                                    valeur["reference"] = reference;
                                    valeur["ancienne_categorie"] = ancienne;
                                    valeur["nouvelle_categorie"] = nouvelle;
                                    audit(req, uid, entrepriseId, "TICKET_CATEGORIE", "TICKET", ticketId, valeur);

                                    Json::Value corps;
                                    corps["message"] = "Catégorie mise à jour.";
                                    callback(HttpResponse::newHttpJsonResponse(corps));
                                },
                                erreurTx,
                                ticketId, uid, "Catégorie : " + ancienne + " → " + nouvelle);
                        },
                        erreurTx,
                        nouvelle, ticketId, entrepriseId); });
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     ticketId, entrepriseId); });
}